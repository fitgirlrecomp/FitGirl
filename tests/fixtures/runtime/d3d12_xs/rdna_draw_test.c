/* Synthetic RDNA2 draw through the normal path: pipelines (console slots 57 and 55), list state
 * (slots 50, 21, 22, 20, 48, 36, 25), DrawInstanced (12), Close, ExecuteCommandLists, a fence, then
 * an exact CPU oracle on the render target. The shaders (rdna_draw_vs.s / rdna_draw_ps.s) are in
 * the title's ABI; vertices, descriptor table and constant buffer are fixture memory. No title
 * input. Freestanding PE caller. */
#include <stdint.h>

#include "../tls/common.h"
__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) void Sleep(DWORD);
__declspec(dllimport) int SetEnvironmentVariableA(const char*, const char*);
__declspec(dllimport) void* VirtualAlloc(void*, unsigned long long, DWORD, DWORD);
typedef struct object {
    void** vtable;
} object;
typedef int (*create_fn)(void*, const void*, const void*, void**);
typedef unsigned (*refcount_fn)(object*);
typedef struct {
    unsigned type;
    int priority;
    unsigned flags, node_mask;
} queue_desc;
typedef struct {
    unsigned dim;
    unsigned long long align, width;
    unsigned height;
    unsigned short depth, mips;
    unsigned format, count, quality, layout, flags;
} res_desc;
typedef int (*queue_fn)(object*, const queue_desc*, const void*, void**);
typedef int (*fence_create_fn)(object*, unsigned long long, unsigned, const void*, void**);
typedef int (*alloc_create_fn)(object*, unsigned, const void*, void**);
typedef int (*list_create_fn)(object*, const void*, object*, void*, const void*, void**);
typedef int (*close_fn)(object*);
typedef void (*exec_fn)(object*, unsigned, object**);
typedef int (*qsignal_fn)(object*, object*, unsigned long long);
typedef int (*wait_fn)(object*, unsigned long long, HANDLE);
typedef int (*committed_fn)(object*, const unsigned*, unsigned, const res_desc*, unsigned, const void*,
                            const void*, unsigned, const void*, const void*, void**);
typedef int (*heap_create_fn)(object*, const void*, const void*, void**);
typedef unsigned long long (*handle_fn)(object*);
typedef int (*pso_fn)(object*, const void*, const void*, void**);
typedef int (*final_fn)(object*, object*, unsigned long long, const void*, const void*, void**);
typedef int (*probe_fn)(void*, const unsigned*, unsigned, unsigned*);
typedef struct { unsigned long long address; unsigned bytes, stride; } vb_view;
typedef struct { float x, y, w, h, zmin, zmax; } viewport;
typedef struct { int l, t, r, b; } rect;
#include "rdna_bytes.h"
static const unsigned char list_iid[16] = {0x90, 0x78, 0x82, 0xc3, 0x24, 0x40, 0x4c, 0x47, 0x98, 0xcf, 0x64, 0x5b, 0x51, 0xdc, 0x48, 0x74};
static const unsigned char allocator_iid[16] = {0xe4, 0xde, 0x02, 0x61, 0x59, 0xaf, 0x09, 0x4b, 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24};
static const unsigned char fence_iid[16] = {0xcf, 0x3d, 0x75, 0x0a, 0xd8, 0xc4, 0x91, 0x4b, 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76};
static const unsigned char device_iid[16] = {0x44, 0xc3, 0x05, 0x54, 0x57, 0xd4, 0x4e, 0x44, 0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39};
static const unsigned char queue_iid[16] = {0xa6, 0x70, 0xc8, 0x0e, 0x7e, 0x5d, 0x22, 0x4c, 0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed};
static const unsigned char resource_iid[16] = {0xbe, 0x42, 0x64, 0x69, 0x2e, 0xa7, 0x59, 0x40, 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad};
static const unsigned char heap_iid[16] = {0x1d, 0x47, 0xfb, 0x8e, 0x6c, 0x61, 0x49, 0x4f, 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51};
/* the console pipeline interface id: ISA graphics pipelines and final pipelines are both created with it */
static const unsigned char final_iid[16] = {0xf3, 0x30, 0x5a, 0x76, 0x24, 0xf6, 0x6f, 0x4c, 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45};
int _fltused;
void* memcpy(void* dst, const void* src, unsigned long long n) {
    unsigned char* d = dst;
    const unsigned char* s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}
#define SZ 32
#define SLOT(o, i) ((o)->vtable[i])

/* One vertex: position, RGBA8 color, uv (24 bytes). */
typedef struct { float x, y, z; unsigned char c[4]; float u, v; } vertex;

static object *dev, *queue, *fence, *alloc, *rt, *rheap;
static unsigned long long rtv_handle, rtv2_handle;
static unsigned long long fence_value;

static float fabsf_(float x) { return x < 0 ? -x : x; }
static unsigned char unorm(float f) {
    if (!(f > 0)) return 0;
    if (f >= 1) return 255;
    return (unsigned char)(f * 255.0f + 0.5f);
}
/* sRGB encoding oracle (IEC 61966-2-1, as D3D12 / Vulkan SRGB attachments write): the 8-bit code
 * whose decoded value is nearest to the linear value v. decode(o) = o/255/12.92 below 0.04045,
 * else ((o/255 + 0.055) / 1.055)^2.4, with t^2.4 = t^2 * fifth_root(t^2) (Newton, no libm). */
static float fifth_root_(float x) {
    if (!(x > 0)) return 0;
    float y = x < 1 ? 0.5f + 0.5f * x : x;
    for (int k = 0; k < 60; ++k) { float y4 = y * y * y * y; y -= (y4 * y - x) / (5 * y4); }
    return y;
}
static float srgb_decode_(unsigned o) {
    const float c = (float)o / 255.0f;
    if (c <= 0.04045f) return c / 12.92f;
    const float t = (c + 0.055f) / 1.055f, t2 = t * t;
    return t2 * fifth_root_(t2);
}
static unsigned char srgb_encode_(float v) {
    unsigned best = 0;
    float best_d = 1e9f;
    for (unsigned o = 0; o < 256; ++o) {
        float d = fabsf_(srgb_decode_(o) - v);
        if (d < best_d) { best_d = d; best = o; }
    }
    return (unsigned char)best;
}
static int near_(unsigned got, unsigned want) {
    for (int c = 0; c < 4; ++c) {
        int g = (got >> (8 * c)) & 255, w = (want >> (8 * c)) & 255;
        if (fabsf_((float)(g - w)) > 1.0f) return 0;
    }
    return 1;
}

typedef struct {
    int set_table;          /* SetGraphicsRootDescriptorTable called */
    unsigned long long table; /* its value */
    unsigned long long vb;
    int clear;              /* clear the target first */
    float clear_rgba[4];
    unsigned filler;        /* draws recorded first with an empty scissor (each takes arena memory) */
    int abandon;            /* close but never execute */
    int second_target;      /* render into the second texture */
    unsigned* late_texel;   /* written after Close, before Execute */
    unsigned late_value;
    const float* blend_factor; /* OMSetBlendFactor, when not null */
    const unsigned long long* dsv; /* depth-stencil view bound with the target */
    float clear_depth;             /* >= 0: ClearDepthStencilView first (when dsv) */
    int keep_depth;                /* do not clear depth */
    object *copy_dst, *copy_src;   /* CopyBufferRegion recorded before the draw, same list */
    unsigned long long copy_bytes;
    unsigned topology;             /* 0: rect list (0x11), else the D3D topology */
    unsigned long long index_va;   /* DrawIndexedInstanced with this index buffer (0: DrawInstanced) */
    unsigned index_format, index_bytes, index_count;
    int base_vertex;
    unsigned vb_vertices;          /* vertices in the IA view (0: 3) */
    unsigned draw_count;           /* DrawInstanced vertex count (0: 3) */
    unsigned long long target_handle; /* render into this RTV (0: rtv_handle / rtv2_handle) */
    int no_draw;                   /* record the clear and state only */
} job;

/* Records one list: optional clear, the draw state, DrawInstanced(3), executes it and waits. */
static int run(const job* j, object* pso) {
    const unsigned long long target = j->target_handle ? j->target_handle : j->second_target ? rtv2_handle : rtv_handle;
    object *al = 0, *l = 0;
    if (((alloc_create_fn)SLOT(dev, 9))(dev, 0, allocator_iid, (void**)&al) || !al) return 0;
    unsigned ld[4] = {0, 2, 1, 0};
    if (((list_create_fn)SLOT(dev, 73))(dev, ld, al, 0, list_iid, (void**)&l) || !l) return 0;
    if (j->clear) ((void (*)(object*, unsigned long long, const float*, unsigned, const void*))SLOT(l, 52))(l, target, j->clear_rgba, 0, 0);
    if (j->copy_dst)
        ((void (*)(object*, object*, unsigned long long, object*, unsigned long long, unsigned long long))SLOT(l, 15))(l, j->copy_dst, 0, j->copy_src, 0, j->copy_bytes);
    if (j->dsv && !j->keep_depth)
        ((void (*)(object*, unsigned long long, unsigned, float, unsigned, unsigned, const void*))SLOT(l, 51))(l, *j->dsv, 1, j->clear_depth, 0, 0, 0);
    ((void (*)(object*, unsigned, const unsigned long long*, unsigned, const void*))SLOT(l, 50))(l, 1, &target, 0, j->dsv);
    viewport vp = {0, 0, SZ, SZ, 0, 1};
    rect sc = {0, 0, SZ, SZ};
    ((void (*)(object*, unsigned, const void*))SLOT(l, 21))(l, 1, &vp);
    ((void (*)(object*, unsigned, const void*))SLOT(l, 22))(l, 1, &sc);
    ((void (*)(object*, unsigned))SLOT(l, 20))(l, j->topology ? j->topology : 0x11); /* rect list by default */
    vb_view v = {j->vb, (j->vb_vertices ? j->vb_vertices : 3) * sizeof(vertex), sizeof(vertex)};
    ((void (*)(object*, unsigned, unsigned, const void*))SLOT(l, 48))(l, 0, 1, &v);
    if (j->set_table) ((void (*)(object*, unsigned, unsigned long long))SLOT(l, 36))(l, 0, j->table);
    ((void (*)(object*, object*))SLOT(l, 25))(l, pso);
    if (j->blend_factor) ((void (*)(object*, const float*))SLOT(l, 23))(l, j->blend_factor);
    if (j->filler) {
        rect none = {0, 0, 0, 0};
        ((void (*)(object*, unsigned, const void*))SLOT(l, 22))(l, 1, &none);
        for (unsigned k = 0; k < j->filler; ++k)
            ((void (*)(object*, unsigned, unsigned, unsigned, unsigned))SLOT(l, 12))(l, 3, 1, 0, 0);
        ((void (*)(object*, unsigned, const void*))SLOT(l, 22))(l, 1, &sc);
    }
    if (j->no_draw) {
    } else if (j->index_va) {
        const unsigned long long iv[2] = {j->index_va, j->index_bytes | ((unsigned long long)j->index_format << 32)};
        ((void (*)(object*, const unsigned long long*))SLOT(l, 47))(l, iv);
        ((void (*)(object*, unsigned, unsigned, unsigned, int, unsigned))SLOT(l, 13))(l, j->index_count, 1, 0, j->base_vertex, 0);
    } else {
        ((void (*)(object*, unsigned, unsigned, unsigned, unsigned))SLOT(l, 12))(l, j->draw_count ? j->draw_count : 3, 1, 0, 0);
    }
    if (((close_fn)SLOT(l, 9))(l)) return 0;
    if (j->abandon) {
        ((refcount_fn)SLOT(l, 2))(l);
        ((refcount_fn)SLOT(al, 2))(al);
        return 1;
    }
    if (j->late_texel)
        *j->late_texel = j->late_value;
    ((exec_fn)SLOT(queue, 10))(queue, 1, &l);
    ++fence_value;
    if (((qsignal_fn)SLOT(queue, 14))(queue, fence, fence_value)) return 0;
    if (((wait_fn)SLOT(fence, 9))(fence, fence_value, 0)) return 0;
    ((refcount_fn)SLOT(l, 2))(l);
    ((refcount_fn)SLOT(al, 2))(al);
    return 1;
}

/* A list holding only ClearDepthStencilView(dsv, flags, depth, stencil, no rects) (console slot
 * 51), executed and waited for. */
static int clear_ds(unsigned long long dsv, unsigned flags, float depth, unsigned stencil) {
    object *al = 0, *l = 0;
    if (((alloc_create_fn)SLOT(dev, 9))(dev, 0, allocator_iid, (void**)&al) || !al) return 0;
    unsigned ld[4] = {0, 2, 1, 0};
    if (((list_create_fn)SLOT(dev, 73))(dev, ld, al, 0, list_iid, (void**)&l) || !l) return 0;
    ((void (*)(object*, unsigned long long, unsigned, float, unsigned, unsigned, const void*))SLOT(l, 51))(l, dsv, flags, depth, stencil, 0, 0);
    if (((close_fn)SLOT(l, 9))(l)) return 0;
    ((exec_fn)SLOT(queue, 10))(queue, 1, &l);
    ++fence_value;
    const int ok = ((qsignal_fn)SLOT(queue, 14))(queue, fence, fence_value) == 0 &&
                   ((wait_fn)SLOT(fence, 9))(fence, fence_value, 0) == 0;
    ((refcount_fn)SLOT(l, 2))(l);
    ((refcount_fn)SLOT(al, 2))(al);
    return ok;
}
/* A DSV of `res` described by `view` (D3D12_DEPTH_STENCIL_VIEW_DESC, 6 dwords) in its own heap. */
static unsigned long long make_dsv(object* res, const unsigned* view) {
    object* h = 0;
    unsigned hd[4] = {3 /* DSV */, 1, 0, 1};
    if (((heap_create_fn)SLOT(dev, 14))(dev, hd, heap_iid, (void**)&h) || !h) return 0;
    const unsigned long long handle = ((handle_fn)SLOT(h, 9))(h);
    ((void (*)(object*, const void*, const void*, unsigned long long))SLOT(dev, 21))(dev, res, view, handle);
    return handle;
}
static unsigned float_bits(float f) {
    unsigned u;
    memcpy(&u, &f, 4);
    return u;
}

/* RDNA2 image descriptor (T#) of a linear one-level 2D RGBA8 texture, and a sampler (S#). */
static void t_sharp(unsigned* t, unsigned long long address, unsigned w, unsigned h, unsigned sel) {
    const unsigned long long a = address >> 8;
    t[0] = (unsigned)a;
    t[1] = (unsigned)((a >> 32) & 0xff) | (56u << 20) | (((w - 1) & 3) << 30);
    t[2] = ((w - 1) >> 2) | ((h - 1) << 14) | (1u << 31);
    t[3] = sel | (9u << 28); /* SW mode 0 (linear), type 2D */
    t[4] = t[5] = t[6] = t[7] = 0;
}
#define SEL_RGBA (4u | (5u << 3) | (6u << 6) | (7u << 9))
#define SEL_BGRA (6u | (5u << 3) | (4u << 6) | (7u << 9))
static void s_sharp(unsigned* s, unsigned linear) {
    s[0] = 2u | (2u << 3) | (2u << 6); /* clamp to the last texel */
    s[1] = 0xf00u << 12;
    s[2] = (linear << 20) | (linear << 22);
    s[3] = 0;
}
/* Byte offset of element (x, y) in a tiled block from its address-bit order ("x0y1...": one
 * coordinate bit per address bit above the element's `elog2` byte bits). */
static unsigned swz_offset_(const char* order, unsigned elog2, unsigned x, unsigned y) {
    unsigned off = 0, b = elog2;
    for (const char* o = order; o[0] && o[1]; o += 2, ++b)
        off |= (((o[0] == 'x' ? x : y) >> (unsigned)(o[1] - '0')) & 1u) << b;
    return off;
}
/* Probes `n` pixels, 16 at a time (XRuntimeProbeTexture's limit); 1 on success. */
static int probe16_(probe_fn probe, void* res, const unsigned* xy, unsigned n, unsigned* px) {
    for (unsigned i = 0; i < n; i += 16)
        if (probe(res, xy + 2 * i, n - i < 16 ? n - i : 16, px + i)) return 0;
    return 1;
}
static unsigned tiled_texel_(unsigned mip, unsigned x, unsigned y) {
    return (x * 7 + 3 + mip * 100) % 256 | (((y * 7 + 5) % 256) << 8) | (((x * 3 + y * 5 + 60 * mip) % 256) << 16) | (255u << 24);
}
static unsigned texel_of(unsigned x, unsigned y) {
    return (40 * x + 30) | ((50 * y + 20) << 8) | ((10 * (x + 4 * y) + 5) << 16) | (255u << 24);
}
/* The textured shader's color for texel channels (0..1) times the constant (0.2, 0.4, 0.6, 1). */
static unsigned shade(const float* c) {
    return (unsigned)unorm(c[0] * 0.2f) | ((unsigned)unorm(c[1] * 0.4f) << 8) |
           ((unsigned)unorm(c[2] * 0.6f) << 16) | ((unsigned)unorm(c[3]) << 24);
}
static void channels(unsigned texel, float* c, int swap) {
    for (int k = 0; k < 4; ++k) {
        const int from = swap && k < 3 ? 2 - k : k;
        c[k] = (float)((texel >> (8 * from)) & 255) / 255.0f;
    }
}
/* CPU oracle for the 4x4 texture over the 16x16 rectangle at (8, 8): u, v of the pixel center;
 * point sampling picks floor(u * 4); bilinear weighs the four neighbours (clamped). */
static unsigned expect_texture(unsigned px_, unsigned py_, const unsigned* texels, int linear, int swap) {
    const float u = ((float)px_ + 0.5f - 8) / 16, v = ((float)py_ + 0.5f - 8) / 16;
    float c[4];
    if (!linear) {
        channels(texels[(int)(v * 4) * 4 + (int)(u * 4)], c, swap);
        return shade(c);
    }
    const float tx = u * 4 - 0.5f, ty = v * 4 - 0.5f;
    const int x0 = (int)(tx + 4) - 4, y0 = (int)(ty + 4) - 4;
    const float fx = tx - (float)x0, fy = ty - (float)y0;
    float sum[4] = {0, 0, 0, 0};
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            const int x = x0 + i < 0 ? 0 : x0 + i > 3 ? 3 : x0 + i, y = y0 + j < 0 ? 0 : y0 + j > 3 ? 3 : y0 + j;
            channels(texels[y * 4 + x], c, swap);
            for (int k = 0; k < 4; ++k)
                sum[k] += c[k] * (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
        }
    return shade(sum);
}
/* Compares 8 pixels of `res` (inside the rectangle: the texture oracle; outside: `clear`). */
static int texture_matches(probe_fn probe, void* res, const unsigned* texels, int linear, int swap, unsigned clear) {
    unsigned px[8], xy[16];
    const unsigned pts[8][2] = {{0, 0}, {31, 31}, {9, 9}, {13, 17}, {22, 10}, {10, 22}, {18, 18}, {23, 23}};
    for (int i = 0; i < 8; ++i) { xy[2 * i] = pts[i][0]; xy[2 * i + 1] = pts[i][1]; }
    if (probe(res, xy, 8, px)) return 0;
    int good = 1;
    for (int i = 0; i < 8; ++i) {
        unsigned want = pts[i][0] < 8 || pts[i][0] >= 24 || pts[i][1] < 8 || pts[i][1] >= 24
                            ? clear
                            : expect_texture(pts[i][0], pts[i][1], texels, linear, swap);
#ifdef RDNA_CONTROL_TEXTURE
        if (i == 3) want ^= 0x00404040;
#endif
        const int tol = linear ? 2 : 1;
        for (int c = 0; c < 4; ++c) {
            const int d = (int)((px[i] >> (8 * c)) & 255) - (int)((want >> (8 * c)) & 255);
            if (d > tol || d < -tol) good = 0;
        }
        if (!good) {
            put("texture pixel "); put_int(i); put(" got "); put_int((long)px[i]); put(" want "); put_int((long)want); put("\n");
            return 0;
        }
    }
    return 1;
}


/* ---- 3D textures (describe_texture_view, VK_IMAGE_TYPE_3D): a T# of type 10 with DEPTH = slices
 * - 1, linear (the layer's layout: rows packed, depth slices one after another). */
static void t_sharp_3d(unsigned* t, unsigned long long address, unsigned w, unsigned h, unsigned d,
                       unsigned img_format) {
    t_sharp(t, address, w, h, SEL_RGBA);
    t[1] = (t[1] & ~(0x1ffu << 20)) | (img_format << 20);
    t[3] = (t[3] & 0x0fffffffu) | (10u << 28); /* type 3D */
    t[4] = d - 1;                               /* DEPTH */
}
/* Texel (x, y, z) of the 4x4x4 RGBA8 volume: distinct in every axis. */
static unsigned texel3_of(unsigned x, unsigned y, unsigned z) {
    return (40 * x + 30) | ((50 * y + 20) << 8) | ((60 * z + 30) << 16) | (255u << 24);
}
static unsigned half_of(float f) { /* exact for the k / 32 values written here (and 1) */
    union { float f; unsigned u; } b;
    b.f = f;
    if (f == 0) return 0;
    return ((((b.u >> 23) & 255) - 127 + 15) << 10) | ((b.u >> 13) & 0x3ff);
}
static float clampf_(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
/* CPU oracle of a 3D sample over the 16x16 rectangle at (8, 8): u, v of the pixel centre, r given;
 * point: floor(coordinate * size); trilinear: the eight neighbours (clamp to edge). `lut`: the
 * 33^3 identity LUT (channel = index / 32), else the 4x4x4 volume of texel3_of. Raw texel out. */
static unsigned expect_volume(unsigned px_, unsigned py_, float r, int linear, int lut) {
    const float u = ((float)px_ + 0.5f - 8) / 16, v = ((float)py_ + 0.5f - 8) / 16;
    const int n = lut ? 33 : 4;
    const float co[3] = {u, v, r};
    int i0[3];
    float f[3];
    for (int a = 0; a < 3; ++a) {
        if (!linear) {
            i0[a] = (int)clampf_(co[a] * (float)n, 0, (float)(n - 1));
            f[a] = 0;
        } else {
            const float t = co[a] * (float)n - 0.5f;
            i0[a] = (int)(t + 64) - 64;
            f[a] = t - (float)i0[a];
        }
    }
    float sum[4] = {0, 0, 0, 0};
    for (int k = 0; k < 8; ++k) {
        int idx[3];
        float w = 1;
        for (int a = 0; a < 3; ++a) {
            const int hi = (k >> a) & 1;
            const int at = i0[a] + hi;
            idx[a] = at < 0 ? 0 : at > n - 1 ? n - 1 : at;
            w *= hi ? f[a] : 1 - f[a];
        }
        if (w == 0) continue;
        float c[4];
        if (lut) {
            for (int a = 0; a < 3; ++a) c[a] = (float)idx[a] / 32;
            c[3] = 1;
        } else {
            channels(texel3_of((unsigned)idx[0], (unsigned)idx[1], (unsigned)idx[2]), c, 0);
        }
        for (int ch = 0; ch < 4; ++ch) sum[ch] += c[ch] * w;
    }
    return (unsigned)unorm(sum[0]) | ((unsigned)unorm(sum[1]) << 8) | ((unsigned)unorm(sum[2]) << 16) |
           ((unsigned)unorm(sum[3]) << 24);
}
/* The 8 probe pixels of texture_matches against expect_volume (outside the rectangle: `clear`). */
static int volume_matches(probe_fn probe, void* res, float r, int linear, int lut, unsigned clear, int quiet) {
    unsigned px[8], xy[16];
    const unsigned pts[8][2] = {{0, 0}, {31, 31}, {9, 9}, {13, 17}, {22, 10}, {10, 22}, {18, 18}, {23, 23}};
    for (int i = 0; i < 8; ++i) { xy[2 * i] = pts[i][0]; xy[2 * i + 1] = pts[i][1]; }
    if (probe(res, xy, 8, px)) return 0;
    for (int i = 0; i < 8; ++i) {
        unsigned want = pts[i][0] < 8 || pts[i][0] >= 24 || pts[i][1] < 8 || pts[i][1] >= 24
                            ? clear
                            : expect_volume(pts[i][0], pts[i][1], r, linear, lut);
#ifdef RDNA_CONTROL_TEXTURE
        if (i == 3) want ^= 0x00404040;
#endif
        const int tol = linear ? 2 : 1;
        for (int c = 0; c < 4; ++c) {
            const int d = (int)((px[i] >> (8 * c)) & 255) - (int)((want >> (8 * c)) & 255);
            if (d > tol || d < -tol) {
                if (!quiet) { put("volume pixel "); put_int(i); put(" got "); put_int((long)px[i]); put(" want "); put_int((long)want); put("\n"); }
                return 0;
            }
        }
    }
    return 1;
}

/* ---- Texture formats (rt/rdna_descriptors.hpp / describe_texture): T#s of other GFX10 image
 * formats over 4x4 textures written here, point-sampled by the textured shader. Each format's
 * texels are encoded from float values, then decoded back by an independent CPU reference
 * decoder (below); the pixel oracle is shade() of the decoded values through the T#'s dst_sel. */
typedef union { float f; unsigned u; } fbits;
static void t_sharp_fmt(unsigned* t, unsigned long long address, unsigned w, unsigned h, unsigned sel,
                        unsigned img) {
    t_sharp(t, address, w, h, sel);
    t[1] = (t[1] & ~(0x1ffu << 20)) | (img << 20);
}
/* Float -> small float bit patterns for values that are exact in them (multiples of 1/8 in
 * [0, 1]): exponent rebiased, mantissa truncated (exact inputs lose nothing). */
static unsigned small_float(float f, unsigned bias, unsigned mant_bits) {
    fbits b; b.f = f;
    if (b.u == 0) return 0;
    const unsigned e = ((b.u >> 23) & 255) - 127 + bias, m = (b.u & 0x7fffff) >> (23 - mant_bits);
    return (e << mant_bits) | m;
}
static float small_float_value(unsigned v, unsigned bias, unsigned mant_bits) { /* reference */
    const unsigned e = v >> mant_bits, m = v & ((1u << mant_bits) - 1);
    float scale = 1.0f;
    if (e == 0) {
        for (unsigned k = 0; k < bias - 1 + mant_bits; ++k) scale *= 0.5f;
        return (float)m * scale; /* denormal */
    }
    float r = 1.0f + (float)m / (float)(1u << mant_bits);
    for (int k = (int)e - (int)bias; k > 0; --k) r *= 2.0f;
    for (int k = (int)e - (int)bias; k < 0; ++k) r *= 0.5f;
    return r;
}
static float pow2_(int e) { float r = 1.0f; for (; e > 0; --e) r *= 2.0f; for (; e < 0; ++e) r *= 0.5f; return r; }
static unsigned bitfield(const unsigned char* b, unsigned lo, unsigned n) {
    unsigned v = 0;
    for (unsigned i = 0; i < n; ++i) v |= ((b[(lo + i) / 8] >> ((lo + i) % 8)) & 1u) << i;
    return v;
}
static void put_bits(unsigned char* b, unsigned* at, unsigned n, unsigned v) {
    for (unsigned i = 0; i < n; ++i, ++*at)
        b[*at / 8] = (unsigned char)((b[*at / 8] & ~(1u << (*at % 8))) | (((v >> i) & 1u) << (*at % 8)));
}
static float bc_565(unsigned c, int ch) { /* bit-replicated to 8 bits, as the BC1 decode */
    const unsigned r5 = c >> 11, g6 = (c >> 5) & 63, b5 = c & 31;
    const unsigned v = ch == 0 ? (r5 << 3 | r5 >> 2) : ch == 1 ? (g6 << 2 | g6 >> 4) : (b5 << 3 | b5 >> 2);
    return (float)v / 255.0f;
}
enum { F_R16_UNORM, F_R16_FLOAT, F_RG8_UNORM, F_RG8_SNORM, F_RG16_UNORM, F_RG16_FLOAT,
       F_R11G11B10_FLOAT, F_R10G10B10A2_UNORM, F_RGBA16_UNORM, F_RGBA16_FLOAT, F_RG32_FLOAT,
       F_RGB9E5, F_RGBA8_SRGB, F_BC1, F_BC4, F_BC3, F_BC7, F_COUNT };
static const struct { const char* name; unsigned img, sel; } kFmt[F_COUNT] = {
    {"R16_UNORM", 7, 4u | (0u << 3) | (0u << 6) | (1u << 9)},
    {"R16_FLOAT", 13, 4u | (0u << 3) | (0u << 6) | (1u << 9)},
    {"R8G8_UNORM", 14, 4u | (5u << 3) | (0u << 6) | (1u << 9)},
    {"R8G8_SNORM", 15, 4u | (5u << 3) | (0u << 6) | (1u << 9)},
    {"R16G16_UNORM", 23, 4u | (5u << 3) | (0u << 6) | (1u << 9)},
    {"R16G16_FLOAT", 29, 4u | (5u << 3) | (0u << 6) | (1u << 9)},
    {"R11G11B10_FLOAT", 36, 4u | (5u << 3) | (6u << 6) | (1u << 9)},
    {"R10G10B10A2_UNORM", 50, SEL_RGBA},
    {"R16G16B16A16_UNORM", 65, SEL_RGBA},
    {"R16G16B16A16_FLOAT", 71, SEL_RGBA},
    {"R32G32_FLOAT", 64, 4u | (5u << 3) | (0u << 6) | (1u << 9)},
    {"R9G9B9E5", 132, 4u | (5u << 3) | (6u << 6) | (1u << 9)},
    {"R8G8B8A8_SRGB", 130, SEL_RGBA},
    {"BC1_UNORM", 169, SEL_RGBA},
    {"BC4_UNORM", 175, 4u | (0u << 3) | (0u << 6) | (1u << 9)},
    {"BC3_UNORM", 173, SEL_RGBA},
    {"BC7_UNORM", 181, SEL_RGBA},
};
/* Writes the 4x4 texture of format `f` at `at` and its reference decode (X, Y, Z, W per texel). */
static void make_format_texture(int f, unsigned char* at, float dec[16][4]) {
    static const unsigned char srgb8[5] = {0, 64, 128, 188, 255};
    static const float srgb_linear[5] = {0.0f, 0.0512694584f, 0.2158605001f, 0.5028864580f, 1.0f};
    for (unsigned i = 0; i < 16; ++i) {
        const unsigned x = i & 3, y = i >> 2;
        const unsigned b[4] = {40 * x + 30, 50 * y + 20, 10 * (x + 4 * y) + 5, 255 - 16 * i}; /* bytes */
        float e[4]; /* multiples of 1/8 in [0, 1] (exact in every float format here) */
        for (unsigned k = 0; k < 4; ++k) e[k] = (float)((i * 3 + k * 5) % 9) / 8.0f;
        unsigned short* h = (unsigned short*)at;
        unsigned* w = (unsigned*)at;
        float* fl = (float*)at;
        float* d = dec[i];
        d[0] = d[1] = d[2] = d[3] = 0;
        switch (f) {
        case F_R16_UNORM: h[i] = (unsigned short)(b[0] * 257); d[0] = (float)h[i] / 65535.0f; break;
        case F_R16_FLOAT: h[i] = (unsigned short)small_float(e[0], 15, 10); d[0] = small_float_value(h[i], 15, 10); break;
        case F_RG8_UNORM: at[2 * i] = (unsigned char)b[0]; at[2 * i + 1] = (unsigned char)b[1];
            d[0] = (float)b[0] / 255.0f; d[1] = (float)b[1] / 255.0f; break;
        case F_RG8_SNORM: at[2 * i] = (unsigned char)(b[0] >> 1); at[2 * i + 1] = (unsigned char)(b[1] >> 1);
            d[0] = (float)(b[0] >> 1) / 127.0f; d[1] = (float)(b[1] >> 1) / 127.0f; break;
        case F_RG16_UNORM: h[2 * i] = (unsigned short)(b[0] * 257 + 3); h[2 * i + 1] = (unsigned short)(b[1] * 251);
            d[0] = (float)h[2 * i] / 65535.0f; d[1] = (float)h[2 * i + 1] / 65535.0f; break;
        case F_RG16_FLOAT:
            for (unsigned k = 0; k < 2; ++k) { h[2 * i + k] = (unsigned short)small_float(e[k], 15, 10); d[k] = small_float_value(h[2 * i + k], 15, 10); }
            break;
        case F_R11G11B10_FLOAT: {
            const unsigned r = small_float(e[0], 15, 6), g = small_float(e[1], 15, 6), bb = small_float(e[2], 15, 5);
            w[i] = r | (g << 11) | (bb << 22);
            d[0] = small_float_value(w[i] & 0x7ff, 15, 6); d[1] = small_float_value((w[i] >> 11) & 0x7ff, 15, 6);
            d[2] = small_float_value(w[i] >> 22, 15, 5);
            break;
        }
        case F_R10G10B10A2_UNORM: {
            const unsigned q[4] = {b[0] * 4 + 1, b[1] * 4 + 2, b[2] * 4, i & 3};
            w[i] = q[0] | (q[1] << 10) | (q[2] << 20) | (q[3] << 30);
            for (unsigned k = 0; k < 3; ++k) d[k] = (float)((w[i] >> (10 * k)) & 1023) / 1023.0f;
            d[3] = (float)(w[i] >> 30) / 3.0f;
            break;
        }
        case F_RGBA16_UNORM:
            for (unsigned k = 0; k < 4; ++k) { h[4 * i + k] = (unsigned short)(b[k] * 257); d[k] = (float)h[4 * i + k] / 65535.0f; }
            break;
        case F_RGBA16_FLOAT:
            for (unsigned k = 0; k < 4; ++k) { h[4 * i + k] = (unsigned short)small_float(e[k], 15, 10); d[k] = small_float_value(h[4 * i + k], 15, 10); }
            break;
        case F_RG32_FLOAT: fl[2 * i] = e[0]; fl[2 * i + 1] = e[1]; d[0] = e[0]; d[1] = e[1]; break;
        case F_RGB9E5: {
            float m = e[0] > e[1] ? e[0] : e[1];
            m = m > e[2] ? m : e[2];
            unsigned ex = 0; /* smallest shared exponent whose 9-bit mantissas hold the largest channel */
            while (ex < 31 && m > 511.0f * pow2_((int)ex - 24)) ++ex;
            unsigned q[3];
            for (unsigned k = 0; k < 3; ++k) { q[k] = (unsigned)(e[k] * pow2_(24 - (int)ex) + 0.5f); d[k] = (float)q[k] * pow2_((int)ex - 24); }
            w[i] = q[0] | (q[1] << 9) | (q[2] << 18) | (ex << 27);
            break;
        }
        case F_RGBA8_SRGB:
            for (unsigned k = 0; k < 3; ++k) { const unsigned j = (i + 2 * k) % 5; at[4 * i + k] = srgb8[j]; d[k] = srgb_linear[j]; }
            at[4 * i + 3] = (unsigned char)b[3]; d[3] = (float)b[3] / 255.0f;
            break;
        default: break;
        }
    }
    if (f == F_BC1 || f == F_BC3) { /* color block: two 565 endpoints (c0 > c1), indices 0 / 1 */
        unsigned char* blk = f == F_BC3 ? at + 8 : at;
        const unsigned c0 = (20u << 11) | (40u << 5) | 10u, c1 = (3u << 11) | (60u << 5) | 29u;
        blk[0] = (unsigned char)c0; blk[1] = (unsigned char)(c0 >> 8); blk[2] = (unsigned char)c1; blk[3] = (unsigned char)(c1 >> 8);
        unsigned idx = 0;
        for (unsigned i = 0; i < 16; ++i) idx |= (((i & 3) + (i >> 2)) & 1u) << (2 * i);
        for (unsigned k = 0; k < 4; ++k) blk[4 + k] = (unsigned char)(idx >> (8 * k));
        for (unsigned i = 0; i < 16; ++i)
            for (int ch = 0; ch < 3; ++ch) { dec[i][ch] = bc_565(((idx >> (2 * i)) & 3) ? c1 : c0, ch); dec[i][3] = 1.0f; }
    }
    if (f == F_BC4 || f == F_BC3) { /* single-channel block: r0 > r1 (8-value mode), indices 0 / 1 */
        const unsigned r0 = 200, r1 = 40;
        at[0] = (unsigned char)r0; at[1] = (unsigned char)r1;
        unsigned pos = 16;
        for (unsigned i = 0; i < 16; ++i) put_bits(at, &pos, 3, (i % 3) == 1);
        for (unsigned i = 0; i < 16; ++i) {
            const float v = (float)(bitfield(at, 16 + 3 * i, 3) ? r1 : r0) / 255.0f;
            if (f == F_BC4) dec[i][0] = v; else dec[i][3] = v;
        }
    }
    if (f == F_BC7) { /* mode 6: RGBA 7.7.7.7 endpoints + p-bits, 4-bit indices (0 -> e0, 15 -> e1) */
        for (unsigned k = 0; k < 16; ++k) at[k] = 0;
        unsigned pos = 0;
        put_bits(at, &pos, 7, 1u << 6);
        const unsigned e0[4] = {100, 20, 60, 127}, e1[4] = {10, 90, 127, 127}, p0 = 1, p1 = 0;
        for (unsigned ch = 0; ch < 4; ++ch) { put_bits(at, &pos, 7, e0[ch]); put_bits(at, &pos, 7, e1[ch]); }
        put_bits(at, &pos, 1, p0);
        put_bits(at, &pos, 1, p1);
        for (unsigned i = 0; i < 16; ++i) {
            const unsigned one = ((i & 3) + (i >> 2)) & 1u;
            put_bits(at, &pos, i == 0 ? 3 : 4, one ? 15 : 0);
            for (unsigned ch = 0; ch < 4; ++ch)
                dec[i][ch] = (float)(one ? (e1[ch] << 1 | p1) : (e0[ch] << 1 | p0)) / 255.0f;
        }
    }
}
/* Point-sampled oracle of a decoded 4x4 texture through dst_sel `sel` (as texture_matches). */
static int format_matches(probe_fn probe, void* res, float dec[16][4], unsigned sel, unsigned clear,
                          int report) {
    unsigned px[8], xy[16];
    const unsigned pts[8][2] = {{0, 0}, {31, 31}, {9, 9}, {13, 17}, {22, 10}, {10, 22}, {18, 18}, {23, 23}};
    for (int i = 0; i < 8; ++i) { xy[2 * i] = pts[i][0]; xy[2 * i + 1] = pts[i][1]; }
    if (probe(res, xy, 8, px)) return 0;
    for (int i = 0; i < 8; ++i) {
        unsigned want = clear;
        if (!(pts[i][0] < 8 || pts[i][0] >= 24 || pts[i][1] < 8 || pts[i][1] >= 24)) {
            const float u = ((float)pts[i][0] + 0.5f - 8) / 16, v = ((float)pts[i][1] + 0.5f - 8) / 16;
            const float* t = dec[(int)(v * 4) * 4 + (int)(u * 4)];
            float c[4];
            for (int k = 0; k < 4; ++k) {
                const unsigned s = (sel >> (3 * k)) & 7;
                c[k] = s >= 4 ? t[s - 4] : s == 1 ? 1.0f : 0.0f;
            }
            want = shade(c);
        }
#ifdef RDNA_CONTROL_TEXTURE
        if (i == 3) want ^= 0x00404040;
#endif
        if (!near_(px[i], want)) {
            if (!report) return 0;
            put("format pixel "); put_int(i); put(" got "); put_int((long)px[i]); put(" want "); put_int((long)want); put("\n");
            return 0;
        }
    }
    return 1;
}

/* Linear to sRGB byte (the encoding a R8G8B8A8_UNORM_SRGB target stores): 1.055 v^(5/12) - 0.055,
 * the root by Newton on y^12 = v^5 from 1 (monotone from above). */
static unsigned char srgb8(float v) {
    if (!(v > 0)) return 0;
    if (v >= 1) return 255;
    float e = 12.92f * v;
    if (v > 0.0031308f) {
        const float t = v * v * v * v * v;
        float y = 1.0f;
        for (int k = 0; k < 96; ++k) {
            const float y11 = y * y * y * y * y * y * y * y * y * y * y;
            y -= (y11 * y - t) / (12.0f * y11);
        }
        e = 1.055f * y - 0.055f;
    }
    return (unsigned char)(e * 255.0f + 0.5f);
}
/* The first draw (interpolated colors times the constant buffer 0.2 0.4 0.6, rectangle 8..24 over
 * a blue clear) at the 8 points: `enc` maps each linear channel to the stored byte. */
static int rect_matches(const unsigned* px, unsigned pts[8][2], unsigned char (*enc)(float), int quiet) {
    int good = 1;
    for (int i = 0; i < 8; ++i) {
        unsigned want;
        const float fx = (float)pts[i][0] + 0.5f, fy = (float)pts[i][1] + 0.5f;
        if (fx < 8 || fx > 24 || fy < 8 || fy > 24) want = 0xffff0000;
        else {
            const float b = (fx - 8) / 16, a = (fy - 8) / 16;
            want = (unsigned)enc((1 - a) * 0.2f) | ((unsigned)enc((a - b) * 0.4f) << 8) |
                   ((unsigned)enc(b * 0.6f) << 16) | (255u << 24);
        }
        if (!near_(px[i], want)) {
            if (!quiet) { put("rect pixel "); put_int(i); put(" got "); put_int((long)px[i]); put(" want "); put_int((long)want); put("\n"); }
            good = 0;
        }
    }
    return good;
}

/* The two-texture shader: image[i] sampled with sampler s, times the second texture (point), times
 * the constant color. */
static int multi_matches(probe_fn probe, void* res, const unsigned* a, int a_linear, const unsigned* b) {
    unsigned px[8], xy[16];
    const unsigned pts[8][2] = {{0, 0}, {31, 31}, {9, 9}, {13, 17}, {22, 10}, {10, 22}, {18, 18}, {23, 23}};
    for (int i = 0; i < 8; ++i) { xy[2 * i] = pts[i][0]; xy[2 * i + 1] = pts[i][1]; }
    if (probe(res, xy, 8, px)) return 0;
    for (int i = 2; i < 8; ++i) {
        const float u = ((float)pts[i][0] + 0.5f - 8) / 16, v = ((float)pts[i][1] + 0.5f - 8) / 16;
        float ca[4] = {0, 0, 0, 0}, cb_[4];
        if (!a_linear) {
            channels(a[(int)(v * 4) * 4 + (int)(u * 4)], ca, 0);
        } else {
            const float tx = u * 4 - 0.5f, ty = v * 4 - 0.5f;
            const int x0 = (int)(tx + 4) - 4, y0 = (int)(ty + 4) - 4;
            const float fx = tx - (float)x0, fy = ty - (float)y0;
            for (int k = 0; k < 4; ++k) {
                const int x = x0 + (k & 1), y = y0 + (k >> 1);
                const int cx = x < 0 ? 0 : x > 3 ? 3 : x, cy = y < 0 ? 0 : y > 3 ? 3 : y;
                float c[4];
                channels(a[cy * 4 + cx], c, 0);
                for (int n = 0; n < 4; ++n) ca[n] += c[n] * ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
            }
        }
        channels(b[(int)(v * 4) * 4 + (int)(u * 4)], cb_, 0);
        float m[4];
        for (int n = 0; n < 4; ++n) m[n] = ca[n] * cb_[n];
        const unsigned want = shade(m);
        for (int c = 0; c < 4; ++c) {
            const int d = (int)((px[i] >> (8 * c)) & 255) - (int)((want >> (8 * c)) & 255);
            if (d > 2 || d < -2) {
                put("multi pixel "); put_int(i); put(" got "); put_int((long)px[i]); put(" want "); put_int((long)want); put("\n");
                return 0;
            }
        }
    }
    return px[0] == 0xffff0000u; /* outside: the clear color */
}

void start(void) {
    void* dll = LoadLibraryW(L"d3d12_xs.dll");
    create_fn create = dll ? (create_fn)GetProcAddress(dll, "D3D12XboxCreateDevice") : 0;
    probe_fn probe = dll ? (probe_fn)GetProcAddress(dll, "XRuntimeProbeTexture") : 0;
    if (!create || !probe) finish(0, 0);
    /* 64 KiB descriptor arena: 16 chunks of 4 KiB, each holding 64 draws (64 bytes each). */
    SetEnvironmentVariableA("D3D12XS_ARENA_BYTES", "65536");
    unsigned params[24] = {0x20004, 0, 0x100000};
    int hr = create(0, params, device_iid, (void**)&dev);
    if (hr == (int)0x80004005) { put("SKIP: no usable Vulkan device\n"); flush(); ExitProcess(77); }
    int pass = check("rdna device created", hr == 0 && dev != 0, 1);
    if (!dev) finish(0, 0);
    queue_desc qd = {0, 0, 0, 0};
    pass &= check("queue and fence", ((queue_fn)SLOT(dev, 8))(dev, &qd, queue_iid, (void**)&queue) == 0 &&
                  ((fence_create_fn)SLOT(dev, 36))(dev, 0, 0, fence_iid, (void**)&fence) == 0, 1);
    /* The render target: a 32x32 RGBA8 committed texture with an RTV in a layer-allocated heap. */
    res_desc td = {3, 0, SZ, SZ, 1, 1, 28, 1, 0, 0, 1 /* ALLOW_RENDER_TARGET */};
    const unsigned props[5] = {1, 0, 0, 1, 1};
    pass &= check("render target texture", ((committed_fn)SLOT(dev, 127))(dev, props, 8, &td, 0, 0, 0, 0, 0, resource_iid, (void**)&rt) == 0 && rt, 1);
    unsigned rh[8] = {2, 4, 0, 1, 0, 0, 0, 0};
    pass &= check("RTV heap", ((heap_create_fn)SLOT(dev, 14))(dev, rh, heap_iid, (void**)&rheap) == 0 && rheap, 1);
    if (!rt || !rheap) finish(0, 0);
    rtv_handle = ((handle_fn)SLOT(rheap, 9))(rheap);
    unsigned rtv[6] = {28, 4, 0, 0, 0, 0};
    ((void (*)(object*, const void*, const void*, unsigned long long))SLOT(dev, 20))(dev, rt, rtv, rtv_handle);
    /* Fixture memory below 4 GiB when possible (the pixel-shader table address is 32-bit): vertices
     * at +0, descriptor table at +0x1000, constant buffer at +0x2000. */
    unsigned char* mem = VirtualAlloc((void*)0x20000000, 0x10000, 0x3000, 4);
    if (!mem) mem = VirtualAlloc(0, 0x10000, 0x3000, 4);
    unsigned char* reserved = VirtualAlloc(0, 0x10000, 0x2000 /* MEM_RESERVE only */, 1);
    pass &= check("fixture memory", mem && reserved && ((unsigned long long)mem >> 32) == 0, 1);
    if (!mem) finish(0, 0);
    vertex* vtx = (vertex*)mem;
    const vertex v0 = {-0.5f, 0.5f, 0, {255, 0, 0, 255}, 0, 0}, v1 = {-0.5f, -0.5f, 0, {0, 255, 0, 255}, 0, 1},
                 v2 = {0.5f, -0.5f, 0, {0, 0, 255, 255}, 1, 1};
    vtx[0] = v0; vtx[1] = v1; vtx[2] = v2;
    unsigned* table = (unsigned*)(mem + 0x1000);
    unsigned long long cb_va = (unsigned long long)(mem + 0x2000);
    float* cb = (float*)(mem + 0x2000);
    cb[8] = 0.2f; cb[9] = 0.4f; cb[10] = 0.6f; cb[11] = 1.0f; /* offset 0x20 */
    table[0] = (unsigned)cb_va;
    table[1] = (unsigned)(cb_va >> 32) | (16u << 16);
    table[2] = 6; /* records of 16 bytes */
    table[3] = 0x0002403c;
    /* Pipelines: slot 57 (ISA graphics pipeline: root signature, blobs a b, then {code, meta} per
     * stage, pixel stage first) and slot 55 (the final pipeline over it). */
    static unsigned char blob_a[16] = {1}, blob_b[16] = {2}, meta[16] = {3};
    unsigned long long d[14] = {0, (unsigned long long)blob_a, 16, (unsigned long long)blob_b, 16,
                                (unsigned long long)rdna_ps, sizeof rdna_ps, (unsigned long long)meta, 16,
                                (unsigned long long)rdna_vs, sizeof rdna_vs, (unsigned long long)meta, 16, 0};
    object *isa = 0, *fin = 0;
    pass &= check("ISA graphics pipeline (slot 57)", ((pso_fn)SLOT(dev, 57))(dev, d, final_iid, (void**)&isa) == 0 && isa, 1);
    /* Final-pipeline state: one dword, then a D3D12_BLEND_DESC (render target 0 from dword 3):
     * blending off, all channels written. */
    unsigned state[83] = {2}; /* one state block: the console stride, 83 dwords (0x14c bytes) */
    state[12] = 0xf;
    pass &= check("final pipeline (slot 55)", isa && ((final_fn)SLOT(dev, 55))(dev, isa, 1, state, final_iid, (void**)&fin) == 0 && fin, 1);
    if (!fin) finish(0, 0);
    unsigned px[16], xy[16];
    unsigned pts[8][2] = {{0, 0}, {31, 31}, {10, 10}, {20, 12}, {12, 20}, {23, 23}, {8, 8}, {15, 15}};
    for (int i = 0; i < 8; ++i) { xy[2 * i] = pts[i][0]; xy[2 * i + 1] = pts[i][1]; }
    /* 1: clear to opaque blue, then draw: inside the rectangle the interpolated colors times the
     * constant buffer; outside, the clear color (the render pass loads, it does not clear). */
    for (int round = 0; round < 3; ++round) { /* repeated: imports are held by the recording and re-made after retirement */
    job j = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}};
    pass &= check("draw executes through the queue", run(&j, fin), 1);
    pass &= check("pixels readable", probe(rt, xy, 8, px) == 0, 1);
    int good = 1;
    for (int i = 0; i < 8; ++i) {
        unsigned want;
        const float fx = (float)pts[i][0] + 0.5f, fy = (float)pts[i][1] + 0.5f;
        if (fx < 8 || fx > 24 || fy < 8 || fy > 24) want = 0xffff0000; /* clear color blue: ABGR 0xffff0000 */
        else {
            const float b = (fx - 8) / 16, a = (fy - 8) / 16;
            const float r = (1 - a) * 0.2f, g = (a - b) * 0.4f, bl = b * 0.6f;
            want = (unsigned)unorm(r) | ((unsigned)unorm(g) << 8) | ((unsigned)unorm(bl) << 16) | (255u << 24);
        }
#ifdef RDNA_CONTROL_WRONG_CB
        if (i == 4) want ^= 0x00404040;
#endif
        if (!near_(px[i], want)) {
            put("pixel mismatch at index "); put_int(i); put(" got "); put_int((long)px[i]); put(" want "); put_int((long)want); put("\n");
            good = 0;
        }
    }
    pass &= check("rect list interpolation x constant buffer matches the oracle; load preserved outside", good, 1);
    Sleep(round == 1 ? 50 : 0);
    }
    /* 2 (negative): no root table set: the draw is refused, the clear color stays. */
    job n1 = {0, 0, (unsigned long long)mem, 1, {0, 1, 0, 1}};
    pass &= check("no root table: list still executes", run(&n1, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("no root table: draw refused, target keeps the clear color", near_(px[2], 0xff00ff00) && near_(px[0], 0xff00ff00), 1);
    /* 3 (negative): the table lies in memory that is reserved but not committed: not importable. */
    job n2 = {1, (unsigned long long)reserved + 0x100, (unsigned long long)mem, 1, {1, 0, 0, 1}};
    pass &= check("uncommitted table: list still executes", run(&n2, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("uncommitted table: draw refused", near_(px[2], 0xff0000ff), 1);
    /* 4 (negative): the vertex buffer lies in uncommitted memory. */
    job n3 = {1, (unsigned long long)table, (unsigned long long)reserved, 1, {1, 1, 0, 1}};
    pass &= check("uncommitted vertex buffer: list still executes", run(&n3, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("uncommitted vertex buffer: draw refused", near_(px[2], 0xff00ffff), 1);
    /* Arena exhaustion and recycling. Every draw takes 64 bytes; 16 chunks of 64 draws. The
     * pause lets the retirement worker return the chunks of earlier submissions. */
    job a = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}, 1023, 0};
    Sleep(200);
    pass &= check("1023 draws then a visible one: executes", run(&a, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("draw 1024 of 1024 still has arena memory (visible)", !near_(px[2], 0xffff0000), 1);
    a.filler = 1024;
    Sleep(200);
    pass &= check("1024 draws then a visible one: executes", run(&a, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("arena exhausted: draw 1025 refused, clear colour kept", near_(px[2], 0xffff0000), 1);
    a.filler = 0;
    Sleep(200);
    pass &= check("after retirement: executes", run(&a, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("chunks returned at retirement (visible again)", !near_(px[2], 0xffff0000), 1);
    job abandoned = {1, (unsigned long long)table, (unsigned long long)mem, 0, {0, 0, 1, 1}, 1023, 1};
    Sleep(200);
    pass &= check("full arena recorded and never submitted", run(&abandoned, fin), 1);
    pass &= check("after releasing the unsubmitted list: executes", run(&a, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("chunks of an unsubmitted list returned (visible)", !near_(px[2], 0xffff0000), 1);

    /* A null first V# (no records): the shader's constant-buffer reads are out of range and read
     * 0, so the color is 0 whatever the vertex color; no memory is needed for it (the title binds
     * such tables). Control: the same draw with the V# restored is not 0. */
    {
        unsigned saved[4];
        for (int k = 0; k < 4; ++k) { saved[k] = table[k]; table[k] = 0; }
        job z = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 1, 0, 1}};
        pass &= check("null constant-buffer V#: list executes", run(&z, fin), 1);
        probe(rt, xy, 8, px);
        pass &= check("null constant-buffer V#: the draw reads zeros", px[6] == 0, 1);
        for (int k = 0; k < 4; ++k) table[k] = saved[k];
        pass &= check("control: with the V# the draw executes", run(&z, fin), 1);
        probe(rt, xy, 8, px);
        pass &= check("control: with the V# the color is not zero", px[6] != 0 && !near_(px[6], 0xff00ff00), 1);
    }

    /* User SGPRs: a pixel shader that also reads s11 (no root argument of this path lands there)
     * is refused; the same inputs drew with rdna_draw_ps above. */
    {
        d[5] = (unsigned long long)rdna_sgpr_ps;
        d[6] = sizeof rdna_sgpr_ps;
        object *isa_g = 0, *gp = 0;
        pass &= check("pipeline reading s11", ((pso_fn)SLOT(dev, 57))(dev, d, final_iid, (void**)&isa_g) == 0 && isa_g &&
                      ((final_fn)SLOT(dev, 55))(dev, isa_g, 1, state, final_iid, (void**)&gp) == 0 && gp, 1);
        job g = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 1, 0, 1}};
        pass &= check("s11 reader: list executes", gp && run(&g, gp), 1);
        probe(rt, xy, 8, px);
        pass &= check("s11 reader: draw refused (the clear stays)", near_(px[6], 0xff00ff00), 1);
        pass &= check("control: the same draw with rdna_draw_ps is not the clear", run(&g, fin) && probe(rt, xy, 8, px) == 0 &&
                      !near_(px[6], 0xff00ff00), 1);
    }

    /* Textures. A second pipeline with the textured pixel shader; a 4x4 linear RGBA8 texture in
     * fixture memory; T# at table byte 0x20, S# at 0x40. Vertex colors give the coordinates. */
    d[5] = (unsigned long long)rdna_tex_ps;
    d[6] = sizeof rdna_tex_ps;
    object *isa_t = 0, *tex = 0;
    pass &= check("textured pipeline", ((pso_fn)SLOT(dev, 57))(dev, d, final_iid, (void**)&isa_t) == 0 && isa_t &&
                  ((final_fn)SLOT(dev, 55))(dev, isa_t, 1, state, final_iid, (void**)&tex) == 0 && tex, 1);
    if (!tex) finish(0, 0);
    vtx[0].c[0] = 0; vtx[0].c[1] = 0; vtx[0].c[2] = 0;       /* uv (0, 0) */
    vtx[1].c[0] = 0; vtx[1].c[1] = 255; vtx[1].c[2] = 0;     /* uv (0, 1) */
    vtx[2].c[0] = 255; vtx[2].c[1] = 255; vtx[2].c[2] = 0;   /* uv (1, 1) */
    unsigned* texels = (unsigned*)(mem + 0x3000);
    unsigned ref[16];
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x)
            ref[4 * y + x] = texels[4 * y + x] = texel_of(x, y);
    t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
    s_sharp(table + 16, 0);
    job t = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}};
    Sleep(200);
    pass &= check("textured draw executes", run(&t, tex), 1);
    pass &= check("point sampling matches the oracle", texture_matches(probe, rt, ref, 0, 0, 0xffff0000), 1);
    /* Texels behind a GPU page mapping whose pool pages are not consecutive (the title's video
     * planes, boot c15/c16): a 2-page GPU range (committed pages of its own holding another
     * pattern) mapped by queue slot 31 to pool pages 3 and 1. A 4x32 RGBA8 texture starts 256
     * bytes before the page boundary (T# addresses are 256-byte units): rows 0-15 in the first
     * page, rows 16-31 in the second. Point-sampled over the rectangle, each probe must show the
     * pool pages' texel; control: not the GPU range's own pattern. */
    {
        unsigned char* gpool = (unsigned char*)VirtualAlloc(0, 4 * 65536, 0x3000, 4);
        unsigned char* gva = (unsigned char*)VirtualAlloc(0, 2 * 65536, 0x3000, 4);
        pass &= check("gathered texture memory", gpool && gva, 1);
        if (gpool && gva) {
#define GTEX(x, y) ((((x) * 60 + 10) & 255) | ((((y) * 8 + 3) & 255) << 8) | (((((x) + (y)) * 5) & 255) << 16) | (255u << 24))
#define GOWN(x, y) ((((y) * 7 + 1) & 255) | (200u << 8) | ((((x) * 50) & 255) << 16) | (255u << 24))
            unsigned* own = (unsigned*)(gva + 65536 - 256);
            unsigned* tail = (unsigned*)(gpool + 3 * 65536 + 65536 - 256); /* rows 0-15 */
            unsigned* head = (unsigned*)(gpool + 1 * 65536);               /* rows 16-31 */
            for (unsigned y = 0; y < 32; ++y)
                for (unsigned x = 0; x < 4; ++x) {
                    own[4 * y + x] = GOWN(x, y);
                    if (y < 16) tail[4 * y + x] = GTEX(x, y);
                    else head[4 * (y - 16) + x] = GTEX(x, y);
                }
            unsigned pool_index = 0xffffffffu;
            const int registered = ((int (*)(object*, unsigned long long, unsigned, void*))SLOT(dev, 74))(
                                       dev, (unsigned long long)gpool, 4, &pool_index) == 0;
            typedef struct { unsigned kind, pool_page, pages; } page_run;
            typedef struct { unsigned long long va; unsigned runs, pad; const page_run* run; } page_mapping;
            const page_run runs[2] = {{1, 3, 1}, {1, 1, 1}};
            const page_mapping m = {(unsigned long long)gva, 2, 0, runs};
            const int mapped = ((int (*)(object*, unsigned, const page_mapping*, unsigned long long, unsigned, unsigned))SLOT(queue, 31))(
                                   queue, 1, &m, (unsigned long long)gpool, 4, 0) == 0;
            pass &= check("pool registered (slot 74), two scattered pool pages mapped (slot 31)", registered && mapped, 1);
            t_sharp(table + 8, (unsigned long long)(gva + 65536 - 256), 4, 32, SEL_RGBA);
            pass &= check("textured draw over the mapping executes", run(&t, tex), 1);
            const unsigned gp[8][2] = {{9, 9}, {23, 9}, {9, 23}, {23, 23}, {16, 15}, {12, 16}, {20, 12}, {13, 22}};
            unsigned gxy[16], gpx[8];
            for (int i = 0; i < 8; ++i) { gxy[2 * i] = gp[i][0]; gxy[2 * i + 1] = gp[i][1]; }
            int gathered = probe(rt, gxy, 8, gpx) == 0, not_own = 1, both_pages = 0;
            for (int i = 0; i < 8; ++i) {
                const float u = ((float)gp[i][0] + 0.5f - 8) / 16, v = ((float)gp[i][1] + 0.5f - 8) / 16;
                const unsigned x = (unsigned)(u * 4), y = (unsigned)(v * 32);
                float c[4];
                channels(GTEX(x, y), c, 0);
                const unsigned want = shade(c);
                channels(GOWN(x, y), c, 0);
                const unsigned wrong = shade(c);
#ifdef RDNA_CONTROL_WRONG_CB
                if (i == 4) gathered = 0;
#endif
                if (!near_(gpx[i], want)) {
                    put("gathered pixel "); put_int(i); put(" got "); put_int((long)gpx[i]); put(" want "); put_int((long)want); put("\n");
                    gathered = 0;
                }
                not_own &= !near_(gpx[i], wrong);
                both_pages |= y >= 16 ? 2 : 1;
            }
            pass &= check("texels gathered from the pool pages behind the mapping match the oracle", gathered && both_pages == 3, 1);
            pass &= check("control: not the GPU range's own pages", not_own, 1);
#undef GTEX
#undef GOWN
            t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
        }
    }
    t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_BGRA);
    pass &= check("textured draw with swizzle executes", run(&t, tex), 1);
    pass &= check("T# dst_sel BGRA swaps the channels", texture_matches(probe, rt, ref, 0, 1, 0xffff0000), 1);
    t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
    s_sharp(table + 16, 1);
    pass &= check("textured draw with linear filter executes", run(&t, tex), 1);
    pass &= check("bilinear sampling matches the oracle", texture_matches(probe, rt, ref, 1, 0, 0xffff0000), 1);
    /* Anisotropic S# (the title's textured draw, boot s14): ratio 2 (4:1), anisotropic-linear xy
     * filters. A screen-aligned quad has an isotropic footprint: the bilinear result. */
    table[16] |= 2u << 9;
    table[18] = (3u << 20) | (3u << 22);
    pass &= check("textured draw with an anisotropic sampler executes", run(&t, tex), 1);
    pass &= check("anisotropic 4:1 on an isotropic footprint matches bilinear", texture_matches(probe, rt, ref, 1, 0, 0xffff0000), 1);
    table[16] = (table[16] & ~(7u << 9)) | (5u << 9); /* ratio 5: beyond 16:1 */
    {
        job r5 = t; /* clears to (0, 0, 1, 1) first */
        unsigned xy[2] = {16, 16}, px[1] = {0};
        pass &= check("ratio 5 sampler: list executes", run(&r5, tex), 1);
        probe(rt, xy, 1, px);
        pass &= check("ratio 5 sampler: draw refused (clear color stays)", near_(px[0], 0xffff0000), 1);
    }
    s_sharp(table + 16, 0);
    t.late_texel = &texels[5];
    t.late_value = ref[5] = 0xff8040c0u;
    pass &= check("texel written between Close and Execute", run(&t, tex), 1);
    pass &= check("texels are read when the list executes", texture_matches(probe, rt, ref, 0, 0, 0xffff0000), 1);
    t.late_texel = 0;

    /* Two textures, the first chosen at run time by indices in the constant buffer. */
    {
        d[5] = (unsigned long long)rdna_multi_ps;
        d[6] = sizeof rdna_multi_ps;
        object *isa_m = 0, *multi = 0;
        pass &= check("two-texture pipeline", ((pso_fn)SLOT(dev, 57))(dev, d, final_iid, (void**)&isa_m) == 0 && isa_m &&
                      ((final_fn)SLOT(dev, 55))(dev, isa_m, 1, state, final_iid, (void**)&multi) == 0 && multi, 1);
        if (!multi) finish(0, 0);
        unsigned images[3][16], second[16];
        for (unsigned k = 0; k < 3; ++k) {
            unsigned* at = (unsigned*)(mem + 0x3400 + 0x100 * k);
            for (unsigned i = 0; i < 16; ++i)
                images[k][i] = at[i] = (255u << 24) | (((60 * k + 11 * i) & 255) << 16) | (((200 - 9 * i) & 255) << 8) | ((90 + 40 * k + 3 * i) & 255);
            t_sharp(table + 0x100 / 4 + 8 * k, (unsigned long long)at, 4, 4, SEL_RGBA);
        }
        unsigned* second_at = (unsigned*)(mem + 0x3800);
        for (unsigned i = 0; i < 16; ++i)
            second[i] = second_at[i] = (255u << 24) | ((255 - 7 * i) << 16) | ((128 + 5 * i) << 8) | (255 - 11 * i);
        t_sharp(table + 0x40 / 4, (unsigned long long)second_at, 4, 4, SEL_RGBA);
        s_sharp(table + 0x200 / 4, 0);
        s_sharp(table + 0x200 / 4 + 4, 1);
        unsigned* index = (unsigned*)cb + 12;
        job mj = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}};
        index[0] = 0; index[1] = 0;
        pass &= check("two textures: draw executes", run(&mj, multi), 1);
        pass &= check("image 0, point sampler, times the second texture", multi_matches(probe, rt, images[0], 0, second), 1);
        index[1] = 2;
        pass &= check("image index 2: draw executes", run(&mj, multi), 1);
        pass &= check("the image index in the constant buffer selects the texture", multi_matches(probe, rt, images[2], 0, second), 1);
        pass &= check("control: the previous image no longer matches", !multi_matches(probe, rt, images[0], 0, second), 1);
        index[0] = 1; index[1] = 1;
        pass &= check("sampler index 1: draw executes", run(&mj, multi), 1);
        pass &= check("the sampler index selects the linear sampler", multi_matches(probe, rt, images[1], 1, second), 1);
        job bad_index = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 1, 0, 1}};
        index[0] = 0; index[1] = 6; /* an empty table entry */
        pass &= check("empty descriptor: list executes", run(&bad_index, multi), 1);
        probe(rt, xy, 8, px);
        /* An all-zero T# is a null descriptor: it samples 0, so the product is 0 (alpha too);
         * outside the rectangle the clear color stays. */
        pass &= check("empty descriptor: sampled as zero", px[6] == 0 && near_(px[0], 0xff00ff00), 1);
        /* Descriptor visibility: what changes between Close and Execute is what the GPU uses. */
        index[0] = 0; index[1] = 0;
        mj.late_texel = &index[1]; mj.late_value = 2;
        pass &= check("index changed after Close: executes", run(&mj, multi), 1);
        pass &= check("the image selected at submission is sampled", multi_matches(probe, rt, images[2], 0, second), 1);
        index[1] = 0;
        mj.late_texel = &table[0x100 / 4]; /* T# dword 0 of entry 0: the address, >> 8 */
        mj.late_value = (unsigned)(((unsigned long long)(mem + 0x3500)) >> 8);
        pass &= check("T# rewritten after Close: executes", run(&mj, multi), 1);
        pass &= check("the descriptor in memory at submission is used", multi_matches(probe, rt, images[1], 0, second), 1);
        t_sharp(table + 0x100 / 4, (unsigned long long)(mem + 0x3400), 4, 4, SEL_RGBA);
        mj.late_texel = &index[1]; mj.late_value = 6; /* an empty entry at submission */
        pass &= check("descriptor emptied after Close: executes", run(&mj, multi), 1);
        probe(rt, xy, 8, px);
        pass &= check("a descriptor emptied before submission samples zero", px[6] == 0, 1);
        index[1] = 0;
        mj.late_texel = &table[0x100 / 4 + 3]; /* entry 0 made tiled in an XOR mode (unsupported) after Close */
        mj.late_value = table[0x100 / 4 + 3] | (27u << 20); /* SW_64KB_R_X */
        pass &= check("descriptor made unsupported after Close: executes", run(&mj, multi), 1);
        pass &= check("an unusable late descriptor keeps the recorded one", multi_matches(probe, rt, images[0], 0, second), 1);
        t_sharp(table + 0x100 / 4, (unsigned long long)(mem + 0x3400), 4, 4, SEL_RGBA);
        mj.late_texel = 0;

        index[0] = 0; index[1] = 0;
        t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
        s_sharp(table + 16, 0);
        d[5] = (unsigned long long)rdna_tex_ps;
        d[6] = sizeof rdna_tex_ps;
    }

    /* Mipmaps. A mipmapped texture in the layer's linear layout (each level starts at the next
     * multiple of 256 bytes, rows packed): every level a solid color, so the output names the
     * level that was sampled. 64x64 over a 16x16 rectangle: 4 texels per pixel, level 2. */
    {
        const unsigned level_color[7] = {0xff0000ffu, 0xff00ff00u, 0xffff0000u, 0xff00ffffu,
                                         0xffff00ffu, 0xffffff00u, 0xffffffffu};
        unsigned char* base = VirtualAlloc(0, 0x10000, 0x3000, 4);
        pass &= check("mip memory", base != 0, 1);
        if (!base) finish(0, 0);
        unsigned at = 0;
        for (unsigned level = 0; level < 7; ++level) {
            const unsigned side = 64u >> level;
            at = (at + 255) & ~255u;
            for (unsigned k = 0; k < side * side; ++k)
                ((unsigned*)(base + at))[k] = level_color[level];
            at += side * side * 4;
        }
        struct mip_case { const char* name; unsigned last_level, min_lod, max_lod, expect; } cases[] = {
            {"derivatives select mip level 2", 6, 0, 15 * 256, 2},
            {"sampler max LOD 0 keeps level 0", 6, 0, 0, 0},
            {"sampler min LOD 3 forces level 3", 6, 3 * 256, 15 * 256, 3},
            {"a T# with one level samples level 0", 0, 0, 15 * 256, 0},
            {"mip filter none samples the base level despite min LOD 3", 6, 3 * 256, 15 * 256, 0},
        };
        for (unsigned i = 0; i < 5; ++i) {
            t_sharp(table + 8, (unsigned long long)base, 64, 64, SEL_RGBA);
            table[8 + 3] |= cases[i].last_level << 16;
            s_sharp(table + 16, 0);
            table[16 + 1] = cases[i].min_lod | (cases[i].max_lod << 12);
            table[16 + 2] = i == 4 ? 0 : 1u << 26; /* mip filter: point (none for the last case) */
            job m = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 0, 1}};
            const int ran = run(&m, tex) && probe(rt, xy, 8, px) == 0;
            float c[4];
            channels(level_color[cases[i].expect], c, 0);
            if (!(ran && near_(px[6], shade(c)))) { put("mip got "); put_int((long)px[6]); put(" want "); put_int((long)shade(c)); put("\n"); }
            pass &= check(cases[i].name, ran && near_(px[6], shade(c)), 1);
        }
        t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
        table[8 + 3] |= 3u << 16; /* four levels of a 4x4 image: more than its chain */
        job m = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 1, 0, 1}};
        pass &= check("impossible mip range: list executes", run(&m, tex), 1);
        probe(rt, xy, 8, px);
        pass &= check("impossible mip range: draw refused", near_(px[6], 0xff00ff00), 1);
        t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
        s_sharp(table + 16, 0);
    }

    /* Textures in the console's tiled layout (rt/texture_swizzle.hpp, RAI-26): the title's packs
     * hold XOR-free GFX10 swizzles and the T# says which (SW_MODE [120:116], the resource's mip
     * count in MAX_MIP [167:164]); the draw path detiles them on the GPU (detile.comp). The texels
     * are placed here from address-bit orders written out independently of the layer's tables
     * (AMD addrlib's GFX10 patterns, 1 pipe):
     *   SW_4KB_S, 4-byte elements:  x0 x1 y0 y1 y2 x2 y3 x3 y4 x4 above the byte bits (32x32 block);
     *   SW_64KB_D, 1-byte elements: x0 x1 x2 y1 y0 y2 x3 y3 y4 x4 y5 x5 y6 x6 y7 x7 (256x256).
     * A 32x32 RGBA8 texture with 6 mips in SW_4KB_S: mips 1-5 are in the tail block at offset 0
     * (8 levels fit a 4 KiB tail, so mip 1 is its level m = 7: byte 0x800 of the tail, element
     * coordinates (16, 0)), mip 0 is the block at 0x1000. The 16x16 rectangle
     * samples at LOD 1: mip filter point reads mip 1 (texel = pixel - 8, the tail path), mip filter
     * none reads mip 0 (texel = 2 (pixel - 8) + 1). A 64x64 R8 texture in SW_64KB_D (1-byte
     * elements: the shader's packed path, and D's Y1-before-Y0 order). Every pixel of the
     * rectangle is compared. Control: the same memory under a linear T# (SW_MODE 0) misses. */
    {
        unsigned char* tiled = VirtualAlloc(0, 0x20000, 0x3000, 4);
        pass &= check("tiled texture memory", tiled != 0, 1);
        if (!tiled) finish(0, 0);
        static const char swz_4ks_4b[] = "x0x1y0y1y2x2y3x3y4x4";
        static const char swz_64kd_1b[] = "x0x1x2y1y0y2x3y3y4x4y5x5y6x6y7x7";
        #define SWZ_OFFSET(order, elog2, x, y) swz_offset_(order, elog2, x, y)
        unsigned xy256[512], px256[256];
        for (unsigned i = 0; i < 256; ++i) { xy256[2 * i] = 8 + i % 16; xy256[2 * i + 1] = 8 + i / 16; }
        for (unsigned y = 0; y < 32; ++y)
            for (unsigned x = 0; x < 32; ++x)
                *(unsigned*)(tiled + 0x1000 + SWZ_OFFSET(swz_4ks_4b, 2, x, y)) = tiled_texel_(0, x, y);
        for (unsigned y = 0; y < 16; ++y)
            for (unsigned x = 0; x < 16; ++x)
                *(unsigned*)(tiled + SWZ_OFFSET(swz_4ks_4b, 2, x + 16, y)) = tiled_texel_(1, x, y);
        struct tiled_case { const char* name; unsigned sw, mip_filter, mip; } tcases[] = {
            {"SW_4KB_S mip 0 (mip filter none): every pixel is its texel", 5, 0, 0},
            {"SW_4KB_S mip 1 in the tail (mip filter point): every pixel is its texel", 5, 1, 1},
            {"control: the same memory under a linear T# does not match", 0, 0, 0},
        };
        for (unsigned i = 0; i < 3; ++i) {
            t_sharp(table + 8, (unsigned long long)tiled, 32, 32, SEL_RGBA);
            table[8 + 3] |= (tcases[i].sw << 20) | (5u << 16); /* SW_MODE, LAST_LEVEL 5 */
            table[8 + 5] = tcases[i].sw ? 5u << 4 : 0;          /* MAX_MIP: 6 mips */
            s_sharp(table + 16, 0);
            table[16 + 2] = tcases[i].mip_filter << 26;
            job tj = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 0, 1}};
            const int ran = run(&tj, tex) && probe16_(probe, rt, xy256, 256, px256);
            unsigned bad = 0, first = 256;
            for (unsigned k = 0; ran && k < 256; ++k) {
                const unsigned x = xy256[2 * k] - 8, y = xy256[2 * k + 1] - 8;
                float c[4];
                channels(tcases[i].mip ? tiled_texel_(1, x, y) : tiled_texel_(0, 2 * x + 1, 2 * y + 1), c, 0);
                if (!near_(px256[k], shade(c))) { ++bad; if (first == 256) first = k; }
            }
            if (ran && bad && tcases[i].sw) { put("tiled: "); put_int((long)bad); put(" pixels differ, first "); put_int((long)first); put(" got "); put_int((long)px256[first]); put("\n"); }
            pass &= check(tcases[i].name, ran && (tcases[i].sw ? bad == 0 : bad > 128), 1);
        }
        /* R8, SW_64KB_D: dst_sel (X, 0, 0, 1), one level; the rectangle covers the 64x64 image 4
         * texels per pixel: texel 4 (pixel - 8) + 2. */
        for (unsigned y = 0; y < 64; ++y)
            for (unsigned x = 0; x < 64; ++x)
                tiled[0x10000 + SWZ_OFFSET(swz_64kd_1b, 0, x, y)] = (unsigned char)(x * 4 + y * 7 + 1);
        for (unsigned i = 0; i < 2; ++i) {
            const unsigned sw = i == 0 ? 10 : 0;
            t_sharp(table + 8, (unsigned long long)(tiled + 0x10000), 64, 64, 4u | (0u << 3) | (0u << 6) | (1u << 9));
            table[8 + 1] = (table[8 + 1] & ~(0x1ffu << 20)) | (1u << 20); /* 8_UNORM */
            table[8 + 3] |= sw << 20;
            table[8 + 5] = 0; /* MAX_MIP 0: one level */
            s_sharp(table + 16, 0);
            job tj = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 0, 1}};
            const int ran = run(&tj, tex) && probe16_(probe, rt, xy256, 256, px256);
            unsigned bad = 0;
            for (unsigned k = 0; ran && k < 256; ++k) {
                const unsigned x = 4 * (xy256[2 * k] - 8) + 2, y = 4 * (xy256[2 * k + 1] - 8) + 2;
                const float c[4] = {(float)(unsigned char)(x * 4 + y * 7 + 1) / 255.0f, 0, 0, 1};
                bad += !near_(px256[k], shade(c));
            }
            pass &= check(i == 0 ? "SW_64KB_D R8 (1-byte elements): every pixel is its texel"
                                 : "control: the R8 memory under a linear T# does not match",
                          ran && (i == 0 ? bad == 0 : bad > 128), 1);
        }
        #undef SWZ_OFFSET
        t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
        table[8 + 5] = 0;
        s_sharp(table + 16, 0);
    }

    /* 2D array textures. Three 4x4 layers, each a solid color, in the layer's linear layout
     * (subresource layer * levels + level, each at the next multiple of 256 bytes); the T# is type
     * 13 with DEPTH = last layer. The slice comes from the constant buffer (offset 0x30): the
     * expected layer is clamp(round(slice), 0, 2), computed here, not by the translator. */
    {
        const unsigned layer_color[3] = {0xff0000ffu, 0xff00ff00u, 0xffff0000u};
        unsigned char* layers = VirtualAlloc(0, 0x10000, 0x3000, 4);
        pass &= check("array memory", layers != 0, 1);
        if (!layers) finish(0, 0);
        for (unsigned k = 0; k < 3; ++k)
            for (unsigned i = 0; i < 16; ++i)
                ((unsigned*)(layers + 256 * k))[i] = layer_color[k];
        d[5] = (unsigned long long)rdna_arr_ps;
        d[6] = sizeof rdna_arr_ps;
        object *isa_a = 0, *arr = 0;
        pass &= check("2D array pipeline", ((pso_fn)SLOT(dev, 57))(dev, d, final_iid, (void**)&isa_a) == 0 && isa_a &&
                      ((final_fn)SLOT(dev, 55))(dev, isa_a, 1, state, final_iid, (void**)&arr) == 0 && arr, 1);
        if (!arr) finish(0, 0);
        struct slice_case { const char* name; float slice; unsigned layer; } slices[] = {
            {"slice 0 samples layer 0", 0.0f, 0},
            {"slice 1 samples layer 1", 1.0f, 1},
            {"slice 1.4 rounds to layer 1", 1.4f, 1},
            {"slice 1.6 rounds to layer 2", 1.6f, 2},
            {"slice 9 clamps to the last layer", 9.0f, 2},
            {"slice -4 clamps to layer 0", -4.0f, 0},
        };
        s_sharp(table + 16, 0);
        for (unsigned i = 0; i < 6; ++i) {
            t_sharp(table + 8, (unsigned long long)layers, 4, 4, SEL_RGBA);
            table[8 + 3] = (table[8 + 3] & 0x0fffffffu) | (13u << 28); /* type 2D array */
            table[8 + 4] = 2; /* DEPTH: last layer */
            cb[12] = slices[i].slice;
            job a = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 0, 1}};
            const int ran = run(&a, arr) && probe(rt, xy, 8, px) == 0;
            if (!(ran && near_(px[6], layer_color[slices[i].layer]))) { put("array got "); put_int((long)px[6]); put("\n"); }
            pass &= check(slices[i].name, ran && near_(px[6], layer_color[slices[i].layer]), 1);
        }
        /* Refusals: the draw is dropped, the cleared white stays. */
        struct refusal { const char* name; unsigned type, word4; object* pipeline; } refusals[] = {
            {"array T# with base array 1: refused", 13, 2u | (1u << 16), arr},
            {"2D T# sampled by a 2D array instruction: refused", 9, 0, arr},
            {"array T# sampled by a 2D instruction: refused", 13, 2, tex},
            {"2D T# with a custom pitch of 8 texels (width 4): refused", 9, 7, tex},
        };
        for (unsigned i = 0; i < 4; ++i) {
            t_sharp(table + 8, (unsigned long long)layers, 4, 4, SEL_RGBA);
            table[8 + 3] = (table[8 + 3] & 0x0fffffffu) | (refusals[i].type << 28);
            table[8 + 4] = refusals[i].word4;
            cb[12] = 1.0f;
            job a = {1, (unsigned long long)table, (unsigned long long)mem, 1, {1, 1, 1, 1}};
            const int ran = run(&a, refusals[i].pipeline) && probe(rt, xy, 8, px) == 0;
            pass &= check(refusals[i].name, ran && near_(px[6], 0xffffffffu), 1);
        }
        /* Positive control of the pitch rule: a pitch equal to the width is the default layout. */
        t_sharp(table + 8, (unsigned long long)layers, 4, 4, SEL_RGBA);
        table[8 + 4] = 3; /* pitch 4 */
        {
            job a = {1, (unsigned long long)table, (unsigned long long)mem, 1, {1, 1, 1, 1}};
            float c[4];
            channels(layer_color[0], c, 0);
            const int ran = run(&a, tex) && probe(rt, xy, 8, px) == 0;
            pass &= check("2D T# whose pitch is its width: sampled", ran && near_(px[6], shade(c)), 1);
        }
        cb[12] = 0;
        t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
        d[5] = (unsigned long long)rdna_tex_ps;
        d[6] = sizeof rdna_tex_ps;
    }

    /* 3D textures (the title's grading pass samples a 33^3 RGBA16F LUT, PS a2f907d8). A 4x4x4
     * RGBA8 volume whose texels differ in x, y and z, in the layer's linear layout (rows packed,
     * slices one after another); r from the constant buffer (offset 0x30). Point sampling per
     * slice and trilinear between slices against the CPU oracle (expect_volume); then a 33^3
     * RGBA16F identity LUT, trilinear (a linear function: the oracle is exact). Controls: the
     * volume bound with DEPTH 2 instead of 4 must miss the oracle; a 2D T# under the 3D
     * instruction and the 3D T# under the 2D one are refused. */
    {
        unsigned char* vol = VirtualAlloc(0, 0x60000, 0x3000, 4);
        pass &= check("3D memory", vol != 0, 1);
        if (!vol) finish(0, 0);
        for (unsigned z = 0; z < 4; ++z)
            for (unsigned y = 0; y < 4; ++y)
                for (unsigned x = 0; x < 4; ++x)
                    ((unsigned*)vol)[(z * 4 + y) * 4 + x] = texel3_of(x, y, z);
        unsigned short* lut = (unsigned short*)(vol + 0x1000);
        for (unsigned z = 0; z < 33; ++z)
            for (unsigned y = 0; y < 33; ++y)
                for (unsigned x = 0; x < 33; ++x) {
                    unsigned short* t = lut + 4 * ((z * 33 + y) * 33 + x);
                    t[0] = (unsigned short)half_of((float)x / 32);
                    t[1] = (unsigned short)half_of((float)y / 32);
                    t[2] = (unsigned short)half_of((float)z / 32);
                    t[3] = (unsigned short)half_of(1.0f);
                }
        d[5] = (unsigned long long)rdna_vol_ps;
        d[6] = sizeof rdna_vol_ps;
        object *isa_v = 0, *vp3 = 0;
        pass &= check("3D pipeline", ((pso_fn)SLOT(dev, 57))(dev, d, final_iid, (void**)&isa_v) == 0 && isa_v &&
                      ((final_fn)SLOT(dev, 55))(dev, isa_v, 1, state, final_iid, (void**)&vp3) == 0 && vp3, 1);
        if (!vp3) finish(0, 0);
        struct vol_case { const char* name; float r; unsigned linear, lut; } cases[] = {
            {"3D point: r 0.125 samples slice 0", 0.125f, 0, 0},
            {"3D point: r 0.6 samples slice 2", 0.6f, 0, 0},
            {"3D point: r 0.95 samples slice 3", 0.95f, 0, 0},
            {"3D trilinear: r 0.5 halfway between slices 1 and 2", 0.5f, 1, 0},
            {"3D trilinear: r 0.3", 0.3f, 1, 0},
            {"3D RGBA16F 33^3 identity LUT, trilinear, r 0.5", 0.5f, 1, 1},
            {"3D RGBA16F 33^3 identity LUT, trilinear, r 0.83", 0.83f, 1, 1},
        };
        for (unsigned i = 0; i < 7; ++i) {
            if (cases[i].lut)
                t_sharp_3d(table + 8, (unsigned long long)lut, 33, 33, 33, 71 /* 16_16_16_16_FLOAT */);
            else
                t_sharp_3d(table + 8, (unsigned long long)vol, 4, 4, 4, 56 /* 8_8_8_8_UNORM */);
            s_sharp(table + 16, cases[i].linear);
            cb[12] = cases[i].r;
            job a = {1, (unsigned long long)table, (unsigned long long)mem, 1, {1, 1, 1, 1}};
            pass &= check(cases[i].name, run(&a, vp3) &&
                          volume_matches(probe, rt, cases[i].r, (int)cases[i].linear, (int)cases[i].lut, 0xffffffffu, 0), 1);
        }
        /* Negative control: the same texels with DEPTH 2 (slices 0, 1 only): r 0.95 reads slice 1. */
        t_sharp_3d(table + 8, (unsigned long long)vol, 4, 4, 2, 56);
        s_sharp(table + 16, 0);
        cb[12] = 0.95f;
        {
            job a = {1, (unsigned long long)table, (unsigned long long)mem, 1, {1, 1, 1, 1}};
            pass &= check("control: 3D T# with DEPTH 2 executes", run(&a, vp3), 1);
            pass &= check("control: 3D T# with DEPTH 2 misses the depth-4 oracle",
                          !volume_matches(probe, rt, 0.95f, 0, 0, 0xffffffffu, 1), 1);
        }
        /* Refusals: the draw is dropped, the cleared white stays. */
        struct refusal3 { const char* name; int volume_t; object* pipeline; } refusals[] = {
            {"2D T# sampled by a 3D instruction: refused", 0, vp3},
            {"3D T# sampled by a 2D instruction: refused", 1, tex},
        };
        for (unsigned i = 0; i < 2; ++i) {
            if (refusals[i].volume_t)
                t_sharp_3d(table + 8, (unsigned long long)vol, 4, 4, 4, 56);
            else
                t_sharp(table + 8, (unsigned long long)vol, 4, 4, SEL_RGBA);
            cb[12] = 0.5f;
            job a = {1, (unsigned long long)table, (unsigned long long)mem, 1, {1, 1, 1, 1}};
            const int ran = run(&a, refusals[i].pipeline) && probe(rt, xy, 8, px) == 0;
            pass &= check(refusals[i].name, ran && near_(px[6], 0xffffffffu), 1);
        }
        cb[12] = 0;
        t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
        s_sharp(table + 16, 0);
        d[5] = (unsigned long long)rdna_tex_ps;
        d[6] = sizeof rdna_tex_ps;
    }

    /* Depth. A D32 texture and DSV; pipelines with a D3D12_DEPTH_STENCIL_DESC attached through the
     * layer bridge. Vertex z is set per case; LOAD keeps depth between lists. */
    {
        typedef int (*depth_state_fn)(void*, const unsigned*);
        depth_state_fn set_depth = (depth_state_fn)GetProcAddress(dll, "XRuntimeSetPipelineDepthState");
        res_desc zd = {3, 0, SZ, SZ, 1, 1, 40 /* D32_FLOAT */, 1, 0, 0, 2 /* ALLOW_DEPTH_STENCIL */};
        object *zres = 0, *zheap = 0, *isa_z = 0, *less = 0, *less_ro = 0, *greater = 0, *plain = 0;
        pass &= check("depth texture", ((committed_fn)SLOT(dev, 127))(dev, props, 8, &zd, 0, 0, 0, 0, 0, resource_iid, (void**)&zres) == 0 && zres, 1);
        unsigned zh[8] = {3, 4, 0, 1, 0, 0, 0, 0};
        pass &= check("DSV heap", ((heap_create_fn)SLOT(dev, 14))(dev, zh, heap_iid, (void**)&zheap) == 0 && zheap, 1);
        if (!zres || !zheap || !set_depth) finish(0, 0);
        unsigned long long dsv = ((handle_fn)SLOT(zheap, 9))(zheap);
        unsigned zv[6] = {40, 3 /* TEXTURE2D */, 0, 0, 0, 0};
        ((void (*)(object*, const void*, const void*, unsigned long long))SLOT(dev, 21))(dev, zres, zv, dsv);
        d[5] = (unsigned long long)rdna_ps; d[6] = sizeof rdna_ps;
        pass &= check("depth pipelines", ((pso_fn)SLOT(dev, 57))(dev, d, final_iid, (void**)&isa_z) == 0 && isa_z &&
                      ((final_fn)SLOT(dev, 55))(dev, isa_z, 1, state, final_iid, (void**)&less) == 0 &&
                      ((final_fn)SLOT(dev, 55))(dev, isa_z, 1, state, final_iid, (void**)&less_ro) == 0 &&
                      ((final_fn)SLOT(dev, 55))(dev, isa_z, 1, state, final_iid, (void**)&greater) == 0 &&
                      ((final_fn)SLOT(dev, 55))(dev, isa_z, 1, state, final_iid, (void**)&plain) == 0, 1);
        const unsigned s_less[4] = {1, 1, 2, 0}, s_less_ro[4] = {1, 0, 2, 0}, s_greater[4] = {1, 1, 5, 0},
                       s_stencil[4] = {1, 1, 2, 1};
        pass &= check("depth states attach", set_depth(less, s_less) == 0 && set_depth(less_ro, s_less_ro) == 0 &&
                      set_depth(greater, s_greater) == 0, 1);
        pass &= check("stencil state refused", set_depth(plain, s_stencil) != 0, 1);
        vtx[0].c[0] = vtx[0].c[1] = vtx[0].c[2] = 255;
        vtx[1].c[0] = vtx[1].c[1] = vtx[1].c[2] = 255;
        vtx[2].c[0] = vtx[2].c[1] = vtx[2].c[2] = 255;
        cb[11] = 1.0f;
        const float drawn_c[4] = {1, 1, 1, 1};
        const unsigned drawn = shade(drawn_c), blue = 0xffff0000u;
        job z = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}};
        z.dsv = &dsv;
#define SET_Z(v_) (vtx[0].z = vtx[1].z = vtx[2].z = (v_))
#define DEPTH_CASE(name, pipeline, zvalue, clear, keep, want)                                         \
        SET_Z(zvalue); z.clear_depth = clear; z.keep_depth = keep;                                    \
        { const int ran = run(&z, pipeline) && probe(rt, xy, 8, px) == 0;                             \
          pass &= check(name, ran && near_(px[6], want), 1); }
        DEPTH_CASE("LESS passes against a far depth", less, 0.5f, 1.0f, 0, drawn)
        DEPTH_CASE("LESS fails against a near depth", less, 0.5f, 0.25f, 0, blue)
        DEPTH_CASE("GREATER passes against that depth", greater, 0.5f, 0.25f, 0, drawn)
        DEPTH_CASE("write: first draw at z 0.3", less, 0.3f, 1.0f, 0, drawn)
        DEPTH_CASE("write: a farther draw is rejected in a later list", less, 0.6f, 0, 1, blue)
        DEPTH_CASE("no write: draw at z 0.3 passes", less_ro, 0.3f, 1.0f, 0, drawn)
        DEPTH_CASE("no write: a farther draw still passes", less, 0.6f, 0, 1, drawn)
        DEPTH_CASE("a pipeline without depth state ignores the view", plain, 0.9f, 0.0f, 0, drawn)

        /* Final-pipeline state blocks as the title writes them (boot s11): a tag, then a public
         * D3D12 description. Tag 0: D3D12_DEPTH_STENCIL_DESC; tag 1: D3D12_RASTERIZER_DESC. */
        object *ds_less = 0, *ds_stencil = 0, *rs[5] = {0};
        unsigned blk[83 * 2];
        for (unsigned k = 0; k < 83 * 2; ++k) blk[k] = 0;
        blk[0] = 0; blk[1] = 1; blk[2] = 1; blk[3] = 2; /* depth on, write all, LESS, no stencil */
        pass &= check("tag 0 pipeline", ((final_fn)SLOT(dev, 55))(dev, isa_z, 1, blk, final_iid, (void**)&ds_less) == 0 && ds_less, 1);
        blk[4] = 1; blk[5] = 0xffff; /* stencil on */
        pass &= check("tag 0 pipeline with stencil", ((final_fn)SLOT(dev, 55))(dev, isa_z, 1, blk, final_iid, (void**)&ds_stencil) == 0 && ds_stencil, 1);
        DEPTH_CASE("tag 0 LESS passes against a far depth", ds_less, 0.5f, 1.0f, 0, drawn)
        DEPTH_CASE("tag 0 LESS fails against a near depth", ds_less, 0.5f, 0.25f, 0, blue)
        DEPTH_CASE("tag 0 with stencil: draw refused", ds_stencil, 0.5f, 1.0f, 0, blue)
        /* Two blocks at the console stride (83 dwords, boot g8): depth (tag 0) then blend (tag 2,
         * no blending, all channels). The second block is read, so this draws like ds_less; the
         * blend block at dword 83 with an unsupported first word must refuse it. */
        {
            object *ds2 = 0, *ds2_bad = 0;
            blk[4] = 0; blk[5] = 0;
            blk[83] = 2; blk[84] = 0; blk[85] = 0; blk[86] = 0; blk[87] = 0; blk[88] = 2; blk[89] = 1; blk[90] = 1;
            blk[91] = 2; blk[92] = 1; blk[93] = 1; blk[94] = 4; blk[95] = 0xf;
            pass &= check("two-block pipeline (depth + blend)", ((final_fn)SLOT(dev, 55))(dev, isa_z, 2, blk, final_iid, (void**)&ds2) == 0 && ds2, 1);
            blk[84] = 1; /* alpha to coverage: not supported */
            pass &= check("two-block pipeline with an unsupported blend block", ((final_fn)SLOT(dev, 55))(dev, isa_z, 2, blk, final_iid, (void**)&ds2_bad) == 0 && ds2_bad, 1);
            DEPTH_CASE("two blocks: LESS passes against a far depth", ds2, 0.5f, 1.0f, 0, drawn)
            DEPTH_CASE("two blocks: LESS fails against a near depth", ds2, 0.5f, 0.25f, 0, blue)
            DEPTH_CASE("two blocks: the second block is read (bad blend refuses)", ds2_bad, 0.5f, 1.0f, 0, blue)
        }

        /* D32S8 and D16 (RAI-22). The title's depth buffers are R32G8X24_TYPELESS (19) resources
         * with D32_FLOAT_S8X24_UINT (20) DSVs, some read-only, and R16_TYPELESS (53) 2D arrays with
         * one D16_UNORM (55) DSV per slice; its first DSV clear is stencil only (flags 2, boot t15).
         * Depth and stencil are read back per aspect (XRuntimeProbeDepthStencil) at (0, 0), which
         * no draw covers, and (15, 15) inside the rectangle. */
        {
            typedef int (*zprobe_fn)(void*, const unsigned*, unsigned, unsigned, unsigned, unsigned*, unsigned*);
            zprobe_fn zprobe = (zprobe_fn)GetProcAddress(dll, "XRuntimeProbeDepthStencil");
            res_desc sd = {3, 0, SZ, SZ, 1, 1, 19 /* R32G8X24_TYPELESS */, 1, 0, 0, 2};
            res_desc hd = {3, 0, SZ, SZ, 2 /* slices */, 1, 53 /* R16_TYPELESS */, 1, 0, 0, 2};
            object *sres = 0, *hres = 0;
            pass &= check("D32S8 texture (R32G8X24_TYPELESS)", ((committed_fn)SLOT(dev, 127))(dev, props, 8, &sd, 0, 0, 0, 0, 0, resource_iid, (void**)&sres) == 0 && sres, 1);
            pass &= check("D16 2D array (R16_TYPELESS, 2 slices)", ((committed_fn)SLOT(dev, 127))(dev, props, 8, &hd, 0, 0, 0, 0, 0, resource_iid, (void**)&hres) == 0 && hres, 1);
            if (!sres || !hres || !zprobe) finish(0, 0);
            const unsigned sv[6] = {20, 3 /* TEXTURE2D */, 0, 0, 0, 0}, sv_ro[6] = {20, 3, 1 /* READ_ONLY_DEPTH */, 0, 0, 0},
                           hv0[6] = {55, 4 /* TEXTURE2DARRAY */, 0, 0 /* mip */, 0 /* first */, 1},
                           hv1[6] = {55, 4, 0, 0, 1, 1};
            unsigned long long dsv_s = make_dsv(sres, sv), dsv_s_ro = make_dsv(sres, sv_ro),
                               dsv_h0 = make_dsv(hres, hv0), dsv_h1 = make_dsv(hres, hv1);
            pass &= check("D32S8 and D16 DSVs", dsv_s && dsv_s_ro && dsv_h0 && dsv_h1, 1);
            const unsigned zxy[4] = {0, 0, 15, 15};
            unsigned zd[2], zs[2], zd1[2], zs1[2];
#define ZREAD(res_, layer_) (zprobe((res_), zxy, 2, 0, (layer_), zd, zs) == 0)
            pass &= check("D32S8 clear depth and stencil (flags 3)",
                          clear_ds(dsv_s, 3, 0.25f, 0x5a) && ZREAD(sres, 0) && zd[0] == float_bits(0.25f) &&
                          zd[1] == float_bits(0.25f) && zs[0] == 0x5a && zs[1] == 0x5a, 1);
#ifdef RDNA_CONTROL_DEPTH_STENCIL
            const unsigned stencil_only = 3; /* control: a clear that ignores the flags writes depth too */
#else
            const unsigned stencil_only = 2;
#endif
            pass &= check("stencil-only clear (flags 2, the title's first) keeps depth",
                          clear_ds(dsv_s, stencil_only, 0.9f, 0xc3) && ZREAD(sres, 0) &&
                          zd[0] == float_bits(0.25f) && zs[0] == 0xc3 && zs[1] == 0xc3, 1);
            pass &= check("depth-only clear (flags 1) keeps stencil",
                          clear_ds(dsv_s, 1, 0.75f, 0x11) && ZREAD(sres, 0) &&
                          zd[0] == float_bits(0.75f) && zs[0] == 0xc3, 1);
            /* D16: 0.25 and 0.75 are 16383.75 and 49151.25 in 1/65535 units (rounding: +-1). */
#define NEAR16(v_, want_) ((v_) + 1 >= (want_) && (v_) <= (want_) + 1)
            const int h_cleared = clear_ds(dsv_h0, 1, 0.25f, 0) && clear_ds(dsv_h1, 1, 0.75f, 0) &&
                                  zprobe(hres, zxy, 2, 0, 0, zd, zs) == 0 && zprobe(hres, zxy, 2, 0, 1, zd1, zs1) == 0;
            pass &= check("D16 array: each slice cleared through its own view",
                          h_cleared && NEAR16(zd[0], 16384u) && NEAR16(zd1[0], 49151u) && zs[0] == 0, 1);
            pass &= check("D16 stencil-only clear: no stencil, depth kept",
                          clear_ds(dsv_h0, 2, 1.0f, 0x7f) && ZREAD(hres, 0) && NEAR16(zd[0], 16384u), 1);
            pass &= check("D16 clear flags 3 on slice 1 clears its depth only there",
                          clear_ds(dsv_h1, 3, 0.5f, 0x7f) && ZREAD(hres, 1) && NEAR16(zd[0], 32768u) &&
                          zprobe(hres, zxy, 2, 0, 0, zd1, zs1) == 0 && NEAR16(zd1[0], 16384u), 1);

            /* Draws through the new DSVs (the pipelines above: LESS, read-only LESS). */
            z.dsv = &dsv_s;
            DEPTH_CASE("D32S8: LESS passes against a far depth", less, 0.5f, 1.0f, 0, drawn)
            DEPTH_CASE("D32S8: LESS fails against a near depth", less, 0.5f, 0.25f, 0, blue)
            pass &= check("stencil 0x77 before a depth draw", clear_ds(dsv_s, 2, 0.0f, 0x77), 1);
            DEPTH_CASE("D32S8: draw at z 0.3 over depth 1", less, 0.3f, 1.0f, 0, drawn)
            {
                float got = -1.0f;
                if (ZREAD(sres, 0)) memcpy(&got, &zd[1], 4);
                pass &= check("D32S8: the draw wrote depth 0.3 inside, kept 1 outside, kept stencil",
                              fabsf_(got - 0.3f) < 1e-6f && zd[0] == float_bits(1.0f) && zs[0] == 0x77 &&
                              zs[1] == 0x77, 1);
            }
            z.dsv = &dsv_s_ro;
            DEPTH_CASE("D32S8 read-only-depth DSV: LESS draw at z 0.2 passes", less, 0.2f, 1.0f, 0, drawn)
            pass &= check("read-only-depth DSV: depth not written", ZREAD(sres, 0) && zd[1] == float_bits(1.0f), 1);
            z.dsv = &dsv_h1;
            DEPTH_CASE("D16 slice 1: LESS passes against a far depth", less, 0.5f, 1.0f, 0, drawn)
            DEPTH_CASE("D16 slice 1: LESS fails against a near depth", less, 0.5f, 0.25f, 0, blue)
            DEPTH_CASE("D16 slice 1: draw at z 0.3 over depth 1", less, 0.3f, 1.0f, 0, drawn)
            pass &= check("D16: the draw wrote slice 1 (0.3), slice 0 untouched",
                          ZREAD(hres, 1) && NEAR16(zd[1], 19661u) && NEAR16(zd[0], 65535u) &&
                          zprobe(hres, zxy, 2, 0, 0, zd1, zs1) == 0 && NEAR16(zd1[1], 16384u), 1);
#undef NEAR16
#undef ZREAD
            z.dsv = &dsv;
        }
        SET_Z(0.0f);
        /* Tag 1 rasterizer: {fill SOLID 3, cull, FrontCounterClockwise, bias 0 0 0, depth clip 1,
         * 0, 0, 0, 0}. The fixture triangle (-0.5, 0.5), (-0.5, -0.5), (0.5, -0.5) is
         * counter-clockwise on the render target. As a triangle list it covers (12, 20) and not
         * (20, 12). */
        struct { const char* name; unsigned cull, ccw, topology; int drawn; } rc[5] = {
            {"cull none: drawn", 1, 1, 4, 1},
            {"cull back, front counter-clockwise: front face drawn", 3, 1, 4, 1},
            {"cull back, front clockwise: back face culled", 3, 0, 4, 0},
            {"cull front, front counter-clockwise: culled", 2, 1, 4, 0},
            {"rect list with cull back, front clockwise: not culled", 3, 0, 0, 1},
        };
        z.dsv = 0;
        for (unsigned i = 0; i < 5; ++i) {
            for (unsigned k = 0; k < 83 * 2; ++k) blk[k] = 0;
            blk[0] = 1; blk[1] = 3; blk[2] = rc[i].cull; blk[3] = rc[i].ccw; blk[7] = 1;
            pass &= check("tag 1 pipeline", ((final_fn)SLOT(dev, 55))(dev, isa_z, 1, blk, final_iid, (void**)&rs[i]) == 0 && rs[i], 1);
            z.topology = rc[i].topology;
            const int ran = run(&z, rs[i]) && probe(rt, xy, 8, px) == 0;
            const unsigned in_want = rc[i].drawn ? drawn : blue;
            const unsigned out_want = rc[i].drawn && rc[i].topology == 0 ? drawn : blue;
            if (!(ran && near_(px[4], in_want) && near_(px[3], out_want))) { put("raster got "); put_int((long)px[4]); put(" "); put_int((long)px[3]); put("\n"); }
            pass &= check(rc[i].name, ran && near_(px[4], in_want) && near_(px[3], out_want), 1);
        }
        /* DrawIndexedInstanced (console slot 13) on the RDNA path, triangle list, cull none: six
         * vertices at +0x200 whose last three are the fixture triangle and whose first three lie
         * off screen; indices {0, 1, 2} with base vertex 3 draw the triangle. Negative controls:
         * base vertex 0 draws nothing; an unknown index format and an index range past the view
         * are refused (nothing drawn). R16 and R32 indices. */
        {
            vertex* six = (vertex*)(mem + 0x200);
            for (unsigned k = 0; k < 3; ++k) {
                six[k] = vtx[k];
                six[k].x = six[k].x * 0.1f + 3.0f; /* off screen */
                six[3 + k] = vtx[k];
            }
            unsigned short* i16 = (unsigned short*)(mem + 0x6000);
            unsigned* i32 = (unsigned*)(mem + 0x6100);
            i16[0] = 0; i16[1] = 1; i16[2] = 2;
            i32[0] = 0; i32[1] = 1; i32[2] = 2;
            job ix = z;
            ix.vb = (unsigned long long)six;
            ix.vb_vertices = 6;
            ix.topology = 4;
            ix.index_count = 3;
            struct { const char* name; unsigned long long va; unsigned format, bytes; int base, drawn; } ic[5] = {
                {"indexed R16, base vertex 3: drawn", (unsigned long long)i16, 57, 6, 3, 1},
                {"indexed R32, base vertex 3: drawn", (unsigned long long)i32, 42, 12, 3, 1},
                {"indexed R16, base vertex 0 (off screen): nothing drawn", (unsigned long long)i16, 57, 6, 0, 0},
                {"indexed with an unknown index format: refused", (unsigned long long)i16, 28, 6, 3, 0},
                {"indexed range past the index view: refused", (unsigned long long)i16, 57, 4, 3, 0},
            };
            for (unsigned i = 0; i < 5; ++i) {
                ix.index_va = ic[i].va;
                ix.index_format = ic[i].format;
                ix.index_bytes = ic[i].bytes;
                ix.base_vertex = ic[i].base;
                const int ran = run(&ix, rs[0]) && probe(rt, xy, 8, px) == 0;
                const unsigned want = ic[i].drawn ? drawn : blue;
                if (!(ran && near_(px[4], want))) { put("indexed got "); put_int((long)px[4]); put("\n"); }
                pass &= check(ic[i].name, ran && near_(px[4], want) && near_(px[3], blue), 1);
            }
        }
        /* Triangle strips (D3D topology 5): four vertices BL, BR, TL, TR. As a strip they cover
         * the quad: (12, 20) and (20, 12) are drawn. The second triangle (BR, TL, TR) is odd: with
         * the strip winding rule it is front-facing like the first, so cull back keeps both.
         * Controls: the same four vertices as a list draw one triangle (BL, BR, TL), which leaves
         * (20, 12) clear; an indexed strip is refused. */
        {
            vertex* quad = (vertex*)(mem + 0x6300);
            const float qx[4] = {-0.5f, 0.5f, -0.5f, 0.5f}, qy[4] = {-0.5f, -0.5f, 0.5f, 0.5f};
            for (unsigned k = 0; k < 4; ++k) {
                quad[k] = vtx[0];
                quad[k].x = qx[k];
                quad[k].y = qy[k];
            }
            job st = z;
            st.vb = (unsigned long long)quad;
            st.vb_vertices = 4;
            st.draw_count = 4;
            st.topology = 5;
            int ran = run(&st, rs[0]) && probe(rt, xy, 8, px) == 0;
            pass &= check("triangle strip: both triangles drawn", ran && near_(px[4], drawn) && near_(px[3], drawn), 1);
            ran = run(&st, rs[1]) && probe(rt, xy, 8, px) == 0;
            pass &= check("triangle strip, cull back: the odd triangle keeps its facing", ran && near_(px[4], drawn) && near_(px[3], drawn), 1);
            st.topology = 4;
            ran = run(&st, rs[0]) && probe(rt, xy, 8, px) == 0;
            pass &= check("control: the same vertices as a list draw one triangle", ran && near_(px[4], drawn) && near_(px[3], blue), 1);
            unsigned short* si = (unsigned short*)(mem + 0x6200);
            si[0] = 0; si[1] = 1; si[2] = 2; si[3] = 3;
            st.topology = 5;
            st.index_va = (unsigned long long)si;
            st.index_format = 57;
            st.index_bytes = 8;
            st.index_count = 4;
            ran = run(&st, rs[0]) && probe(rt, xy, 8, px) == 0;
            pass &= check("indexed triangle strip: refused (nothing drawn)", ran && near_(px[4], blue) && near_(px[3], blue), 1);
        }
        z.topology = 0;
        blk[1] = 2; /* wireframe */
        object* wire = 0;
        pass &= check("tag 1 wireframe pipeline", ((final_fn)SLOT(dev, 55))(dev, isa_z, 1, blk, final_iid, (void**)&wire) == 0 && wire, 1);
        {
            const int ran = run(&z, wire) && probe(rt, xy, 8, px) == 0;
            pass &= check("tag 1 wireframe: draw refused", ran && near_(px[6], blue), 1);
        }
    }

    /* Visibility inside one list: a CopyBufferRegion recorded before the draw rewrites the texels
     * the draw samples. The texel copy into the draw's image is recorded after it, so the draw sees
     * the new texels (D3D12 order within a list). */
    {
        typedef int (*placed_fn)(object*, unsigned long long, const res_desc*, unsigned, const void*, const void*, void**);
        unsigned* fresh = VirtualAlloc(0, 0x10000, 0x3000, 4);
        unsigned newref[16];
        for (unsigned i = 0; i < 16; ++i)
            newref[i] = fresh[i] = 0xff000000u | ((17 * i) << 16) | ((255 - 13 * i) << 8) | (5 + 15 * i);
        res_desc bd = {1, 0, 64, 1, 1, 1, 0, 1, 0, 1, 0};
        object *dst = 0, *src = 0;
        pass &= check("placed buffers over the texels and their new contents",
                      fresh && ((placed_fn)SLOT(dev, 133))(dev, (unsigned long long)texels, &bd, 0xffffffffu, 0, resource_iid, (void**)&dst) == 0 && dst &&
                          ((placed_fn)SLOT(dev, 133))(dev, (unsigned long long)fresh, &bd, 0xffffffffu, 0, resource_iid, (void**)&src) == 0 && src, 1);
        if (!dst || !src) finish(0, 0);
        vtx[0].c[0] = 0; vtx[0].c[1] = 0; vtx[1].c[0] = 0; vtx[1].c[1] = 255; vtx[2].c[0] = 255; vtx[2].c[1] = 255;
        vtx[0].z = vtx[1].z = vtx[2].z = 0;
        t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
        s_sharp(table + 16, 0);
        job c = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}};
        c.copy_dst = dst; c.copy_src = src; c.copy_bytes = 64;
        pass &= check("copy then draw in one list executes", run(&c, tex), 1);
        pass &= check("the draw samples the texels the copy wrote", texture_matches(probe, rt, newref, 0, 0, 0xffff0000), 1);
        pass &= check("control: not the texels before the copy", !texture_matches(probe, rt, ref, 0, 0, 0xffff0000), 1);
        for (unsigned i = 0; i < 16; ++i)
            texels[i] = ref[i];
        ((refcount_fn)SLOT(dst, 2))(dst);
        ((refcount_fn)SLOT(src, 2))(src);
    }

    /* Refusals: the draw is dropped and the clear color stays. */
    job bad = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 1, 0, 1}};
    table[8 + 3] |= 27u << 20; /* a tiled SW mode not modelled (SW_64KB_R_X: pipe / bank XOR) */
    pass &= check("tiled T#: list executes", run(&bad, tex), 1);
    probe(rt, xy, 8, px);
    pass &= check("tiled T#: draw refused", near_(px[6], 0xff00ff00), 1);
    t_sharp(table + 8, (unsigned long long)reserved, 4, 4, SEL_RGBA);
    pass &= check("uncommitted texels: list executes", run(&bad, tex), 1);
    probe(rt, xy, 8, px);
    pass &= check("uncommitted texels: draw refused", near_(px[6], 0xff00ff00), 1);
    t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
    table[16] = 6u | (6u << 3) | (6u << 6); /* clamp to border */
    pass &= check("border clamp S#: list executes", run(&bad, tex), 1);
    probe(rt, xy, 8, px);
    pass &= check("border clamp S#: draw refused", near_(px[6], 0xff00ff00), 1);
    s_sharp(table + 16, 0);


    /* Texture formats beyond RGBA8 (see make_format_texture): one 4x4 texture per format, each
     * at its own 256-byte-aligned address; point sampling against the reference decode. */
    {
        unsigned char* fmem = VirtualAlloc(0, 0x10000, 0x3000, 4);
        static float dec[16][4];
        int all = fmem != 0;
        for (int f = 0; fmem && f < F_COUNT; ++f) {
            unsigned char* at = fmem + 0x100 * (unsigned)(f + 1);
            make_format_texture(f, at, dec);
            t_sharp_fmt(table + 8, (unsigned long long)at, 4, 4, kFmt[f].sel, kFmt[f].img);
            s_sharp(table + 16, 0);
            const int ok_f = run(&t, tex) && format_matches(probe, rt, dec, kFmt[f].sel, 0xffff0000, 1);
            if (!ok_f) { put("format "); put(kFmt[f].name); put(" does not match its oracle\n"); }
            all &= ok_f;
        }
        pass &= check("17 texture formats (R16, RG8, RG16, R11G11B10F, RGB10A2, RGBA16, RG32F, RGB9E5, sRGB, BC1/3/4/7) match their reference decode", all, 1);
        /* Negative control: the R16_UNORM texels under an R16_FLOAT T# (the same bits read as halves;
         * an R8G8 T# would not do: b * 257 has equal bytes) are not its oracle. */
        if (fmem) {
            unsigned char* at = fmem + 0x100 * (unsigned)(F_R16_UNORM + 1);
            make_format_texture(F_R16_UNORM, at, dec);
            t_sharp_fmt(table + 8, (unsigned long long)at, 4, 4, kFmt[F_R16_UNORM].sel, 13);
            pass &= check("control: R16_UNORM texels read as R16_FLOAT miss the R16 oracle",
                          run(&t, tex) && !format_matches(probe, rt, dec, kFmt[F_R16_UNORM].sel, 0xffff0000, 0), 1);
        }
        t_sharp(table + 8, (unsigned long long)texels, 4, 4, SEL_RGBA);
        s_sharp(table + 16, 0);
    }

    /* Render to texture: draw into the first target, then sample it from a second target with a
     * full-screen rectangle; every pixel is the first target's texel times the constant. */
    object* rt2 = 0;
    pass &= check("second render target", ((committed_fn)SLOT(dev, 127))(dev, props, 8, &td, 0, 0, 0, 0, 0, resource_iid, (void**)&rt2) == 0 && rt2, 1);
    if (!rt2) finish(0, 0);
    rtv2_handle = rtv_handle + 128;
    ((void (*)(object*, const void*, const void*, unsigned long long))SLOT(dev, 20))(dev, rt2, rtv, rtv2_handle);
    pass &= check("first pass executes", run(&t, tex), 1);
    unsigned a_px[8], a_xy[16] = {2, 2, 29, 29, 9, 9, 13, 17, 22, 10, 10, 22, 18, 18, 23, 23};
    pass &= check("first target readable", probe(rt, a_xy, 8, a_px) == 0, 1);
    vertex* full = (vertex*)(mem + 0x100);
    const vertex f0 = {-1, 1, 0, {0, 0, 0, 255}, 0, 0}, f1 = {-1, -1, 0, {0, 255, 0, 255}, 0, 0},
                 f2 = {1, -1, 0, {255, 255, 0, 255}, 0, 0};
    full[0] = f0; full[1] = f1; full[2] = f2;
    const unsigned long long rt_va = ((handle_fn)SLOT(rt, 11))(rt);
    t_sharp(table + 8, rt_va, SZ, SZ, SEL_RGBA);
    job second = {1, (unsigned long long)table, (unsigned long long)full, 1, {1, 0, 0, 1}};
    second.second_target = 1;
    pass &= check("second pass samples the first target", run(&second, tex), 1);
    probe(rt2, a_xy, 8, px);
    int chained = 1;
    for (int i = 0; i < 8; ++i) {
        float c[4];
        channels(a_px[i], c, 0);
        chained &= near_(px[i], shade(c));
    }
    pass &= check("render-to-texture: second target = first target x constant", chained, 1);
    /* Sampling the target being drawn is refused. */
    second.second_target = 0;
    second.clear_rgba[0] = 0; second.clear_rgba[1] = 1;
    pass &= check("feedback loop: list executes", run(&second, tex), 1);
    probe(rt, a_xy, 8, px);
    pass &= check("feedback loop: draw refused", near_(px[2], 0xff00ff00), 1);

    /* RGBA8 render targets drawn in the view's encoding (the title's grading pass PS a2f907d8
     * writes a R8G8B8A8_UNORM_SRGB resource through a UNORM view): the first draw through an sRGB
     * view stores the sRGB encoding of its linear values, through a UNORM view the values as they
     * are; a TYPELESS resource through an sRGB view as well. RTVs in heap slots 2 and 3. */
    {
        const vertex saved_vtx[3] = {vtx[0], vtx[1], vtx[2]};
        float saved_cb[4];
        for (int k = 0; k < 4; ++k) saved_cb[k] = cb[8 + k];
        vtx[0] = v0; vtx[1] = v1; vtx[2] = v2;
        cb[8] = 0.2f; cb[9] = 0.4f; cb[10] = 0.6f; cb[11] = 1.0f;
        const unsigned long long saved_rtv2 = rtv2_handle;
        res_desc sd = td, yd = td;
        sd.format = 29; /* R8G8B8A8_UNORM_SRGB */
        yd.format = 27; /* R8G8B8A8_TYPELESS */
        object *srt = 0, *yrt = 0;
        pass &= check("sRGB and TYPELESS render targets",
                      ((committed_fn)SLOT(dev, 127))(dev, props, 8, &sd, 0, 0, 0, 0, 0, resource_iid, (void**)&srt) == 0 && srt &&
                      ((committed_fn)SLOT(dev, 127))(dev, props, 8, &yd, 0, 0, 0, 0, 0, resource_iid, (void**)&yrt) == 0 && yrt, 1);
        if (!srt || !yrt) finish(0, 0);
        const unsigned srgb_rtv[6] = {29, 4, 0, 0, 0, 0}, unorm_rtv[6] = {28, 4, 0, 0, 0, 0};
        typedef void (*rtv_fn)(object*, const void*, const void*, unsigned long long);
        rtv2_handle = rtv_handle + 256;
        ((rtv_fn)SLOT(dev, 20))(dev, srt, srgb_rtv, rtv2_handle);
        job s = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}};
        s.second_target = 1;
        pass &= check("sRGB target: draw executes", run(&s, fin), 1);
        pass &= check("sRGB target: pixels readable", probe(srt, xy, 8, px) == 0, 1);
        pass &= check("sRGB target stores the sRGB encoding of the draw's values", rect_matches(px, pts, srgb8, 0), 1);
        pass &= check("control: the sRGB target's bytes miss the linear (UNORM) oracle", !rect_matches(px, pts, unorm, 1), 1);
        /* The title's case: a UNORM view of the sRGB resource stores the values as they are. */
        ((rtv_fn)SLOT(dev, 20))(dev, srt, unorm_rtv, rtv2_handle);
        pass &= check("UNORM view of an sRGB resource (the grading pass's cast): draw executes", run(&s, fin), 1);
        probe(srt, xy, 8, px);
        pass &= check("UNORM view of an sRGB resource stores the linear values", rect_matches(px, pts, unorm, 0), 1);
        pass &= check("control: those bytes miss the sRGB oracle", !rect_matches(px, pts, srgb8, 1), 1);
        /* A view that is not RGBA8 (B8G8R8A8_UNORM) is refused. */
        const unsigned bgra_rtv[6] = {87, 4, 0, 0, 0, 0};
        ((rtv_fn)SLOT(dev, 20))(dev, srt, bgra_rtv, rtv2_handle);
        s.clear_rgba[0] = 0; s.clear_rgba[1] = 1; s.clear_rgba[2] = 0;
        pass &= check("BGRA8 view of an sRGB resource: list executes", run(&s, fin), 1);
        probe(srt, xy, 8, px);
        pass &= check("BGRA8 view of an sRGB resource: draw refused (clear kept)", near_(px[2], 0xff00ff00), 1);
        /* TYPELESS resource (MUTABLE_FORMAT image) through an sRGB view. */
        rtv2_handle = rtv_handle + 384;
        ((rtv_fn)SLOT(dev, 20))(dev, yrt, srgb_rtv, rtv2_handle);
        s.clear_rgba[1] = 0; s.clear_rgba[2] = 1;
        pass &= check("TYPELESS target, sRGB view: draw executes", run(&s, fin), 1);
        pass &= check("TYPELESS target: pixels readable", probe(yrt, xy, 8, px) == 0, 1);
        pass &= check("TYPELESS target through an sRGB view stores the sRGB encoding", rect_matches(px, pts, srgb8, 0), 1);
        /* Sampling the sRGB resource through the other encoding: drawn through its sRGB view, then
         * sampled by the textured shader into the second target with a UNORM T# (the stored bytes
         * as they are: second target = bytes x constant). Control: an sRGB T# decodes them. */
        rtv2_handle = rtv_handle + 256;
        ((rtv_fn)SLOT(dev, 20))(dev, srt, srgb_rtv, rtv2_handle);
        pass &= check("sRGB target drawn again", run(&s, fin), 1);
        unsigned s_px[8];
        pass &= check("sRGB target readable", probe(srt, a_xy, 8, s_px) == 0, 1);
        unsigned saved_t[8];
        for (int k = 0; k < 8; ++k) saved_t[k] = table[8 + k];
        rtv2_handle = saved_rtv2;
        const unsigned long long srt_va = ((handle_fn)SLOT(srt, 11))(srt);
        job x = {1, (unsigned long long)table, (unsigned long long)full, 1, {1, 0, 0, 1}};
        x.second_target = 1;
        for (int enc = 0; enc < 2; ++enc) {
            t_sharp_fmt(table + 8, srt_va, SZ, SZ, SEL_RGBA, enc ? 130u : 56u);
            pass &= check(enc ? "sRGB T# of the sRGB target: executes" : "UNORM T# of the sRGB target: executes", run(&x, tex), 1);
            probe(rt2, a_xy, 8, px);
            int raw = 1;
            for (int i = 0; i < 8; ++i) {
                float c[4];
                channels(s_px[i], c, 0);
                raw &= near_(px[i], shade(c));
            }
            if (enc) pass &= check("control: an sRGB T# decodes (drawn, not the stored bytes x constant)", !raw && !near_(px[2], 0xff0000ff), 1);
            else pass &= check("UNORM T# of the sRGB target samples the stored bytes", raw, 1);
        }
        for (int k = 0; k < 8; ++k) table[8 + k] = saved_t[k];
        rtv2_handle = saved_rtv2;
        vtx[0] = saved_vtx[0]; vtx[1] = saved_vtx[1]; vtx[2] = saved_vtx[2];
        for (int k = 0; k < 4; ++k) cb[8 + k] = saved_cb[k];
    }

    /* Blend state. Source = interpolated white times the constant (0.2, 0.4, 0.6, alpha); the
     * target is cleared to a known color; every expectation is computed here. */
    vtx[0].c[0] = vtx[0].c[1] = vtx[0].c[2] = 255;
    vtx[1].c[0] = vtx[1].c[1] = vtx[1].c[2] = 255;
    vtx[2].c[0] = vtx[2].c[1] = vtx[2].c[2] = 255;
    cb[11] = 0.25f; /* source alpha */
    const float src[4] = {0.2f, 0.4f, 0.6f, 0.25f}, dst[4] = {0.8f, 0.4f, 0.0f, 1.0f};
    const float factor[4] = {0.5f, 0.25f, 1.0f, 0.5f};
    struct blend_case {
        const char* name;
        unsigned enable, s, d, op, sa, da, opa, mask;
        const float* bf;
    } cases[] = {
        {"blend off, all channels", 0, 2, 1, 1, 2, 1, 1, 0xf, 0},
        {"source alpha / inverse source alpha", 1, 5, 6, 1, 2, 6, 1, 0xf, 0},
        {"additive", 1, 2, 2, 1, 2, 2, 1, 0xf, 0},
        {"reverse subtract", 1, 2, 2, 3, 2, 1, 1, 0xf, 0},
        {"blend factor from OMSetBlendFactor", 1, 14, 1, 1, 2, 1, 1, 0xf, factor},
        {"default blend factor is one", 1, 14, 1, 1, 2, 1, 1, 0xf, 0},
        {"write mask red and blue", 0, 2, 1, 1, 2, 1, 1, 0x5, 0},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const struct blend_case* c = &cases[i];
        unsigned bs[83] = {2};
        bs[3] = c->enable; bs[5] = c->s; bs[6] = c->d; bs[7] = c->op; bs[8] = c->sa; bs[9] = c->da;
        bs[10] = c->opa; bs[11] = 4; bs[12] = c->mask;
        object *bp = 0;
        int made = ((final_fn)SLOT(dev, 55))(dev, isa, 1, bs, final_iid, (void**)&bp) == 0 && bp;
        job bj = {1, (unsigned long long)table, (unsigned long long)mem, 1, {dst[0], dst[1], dst[2], dst[3]}};
        bj.blend_factor = c->bf;
        made = made && run(&bj, bp) && probe(rt, a_xy, 8, px) == 0;
        float out[4];
        for (int k = 0; k < 4; ++k) {
            const int alpha = k == 3;
            const unsigned fs = alpha ? c->sa : c->s, fd = alpha ? c->da : c->d, op = alpha ? c->opa : c->op;
            float s_ = src[k], d_ = dst[k];
            if (c->enable) {
                const float one_src[2] = {src[3], 1 - src[3]};
                s_ *= fs == 1 ? 0 : fs == 2 ? 1 : fs == 5 ? one_src[0] : fs == 14 ? (c->bf ? c->bf[k] : 1) : one_src[1];
                d_ *= fd == 1 ? 0 : fd == 2 ? 1 : fd == 5 ? one_src[0] : one_src[1];
                out[k] = op == 1 ? s_ + d_ : op == 3 ? d_ - s_ : s_ - d_;
            } else {
                out[k] = src[k];
            }
            if (!((c->mask >> k) & 1)) out[k] = dst[k];
        }
        const unsigned want = (unsigned)unorm(out[0]) | ((unsigned)unorm(out[1]) << 8) |
                              ((unsigned)unorm(out[2]) << 16) | ((unsigned)unorm(out[3]) << 24);
        /* pixel 2 (9, 9) lies inside the rectangle; pixel 0 (2, 2) outside keeps the clear */
        const unsigned clear = (unsigned)unorm(dst[0]) | ((unsigned)unorm(dst[1]) << 8) |
                               ((unsigned)unorm(dst[2]) << 16) | ((unsigned)unorm(dst[3]) << 24);
        const int good = made && near_(px[2], want) && near_(px[0], clear);
        if (!good) { put("blend got "); put_int((long)px[2]); put(" want "); put_int((long)want); put("\n"); }
        pass &= check(c->name, good, 1);
        if (bp) ((refcount_fn)SLOT(bp, 2))(bp);
    }
    {
        unsigned bs[83] = {2};
        bs[3] = 1; bs[5] = 16 /* dual source */; bs[6] = 1; bs[7] = 1; bs[8] = 2; bs[9] = 1; bs[10] = 1; bs[12] = 0xf;
        object* bp = 0;
        ((final_fn)SLOT(dev, 55))(dev, isa, 1, bs, final_iid, (void**)&bp);
        job bj = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 1, 0, 1}};
        pass &= check("unsupported blend factor: list executes", bp && run(&bj, bp), 1);
        probe(rt, a_xy, 8, px);
        pass &= check("unsupported blend factor: draw refused", near_(px[2], 0xff00ff00), 1);
    }

    /* Render target formats beyond RGBA8 UNORM (rt::view_format): an R8G8B8A8_UNORM_SRGB RTV (DXGI
     * 29) over the R8G8B8A8_UNORM texture encodes on write, as D3D12 (the title's grading pass
     * writes its intermediate so). Cleared through the UNORM view; inside the rectangle every
     * colour channel must be the sRGB encoding of the shader's linear output, alpha unencoded.
     * Negative control: the same pixels against the unencoded value must not match. */
    {
        const unsigned long long srgb_handle = rtv_handle + 384; /* heap slot 3 */
        unsigned srgb_rtv[6] = {29, 4, 0, 0, 0, 0};
        ((void (*)(object*, const void*, const void*, unsigned long long))SLOT(dev, 20))(dev, rt, srgb_rtv, srgb_handle);
        /* The inputs of section 1 again (later sections changed vertices, table and CB); the
         * state is put back afterwards for the sections that follow. */
        vertex saved_vtx[3] = {vtx[0], vtx[1], vtx[2]};
        float saved_cb[64];
        unsigned saved_table[4] = {table[0], table[1], table[2], table[3]};
        for (int k = 0; k < 64; ++k) saved_cb[k] = cb[k];
        vtx[0] = v0; vtx[1] = v1; vtx[2] = v2;
        for (int k = 0; k < 64; ++k) cb[k] = 0;
        cb[8] = 0.2f; cb[9] = 0.4f; cb[10] = 0.6f; cb[11] = 1.0f;
        table[0] = (unsigned)cb_va;
        table[1] = (unsigned)(cb_va >> 32) | (16u << 16);
        table[2] = 6;
        table[3] = 0x0002403c;
        job sj = {1, (unsigned long long)table, (unsigned long long)mem, 0, {0, 0, 0, 0}};
        sj.target_handle = srgb_handle;
        job clear = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}};
        clear.no_draw = 1;
        pass &= check("SRGB RTV: clear (UNORM view) executes", run(&clear, fin), 1);
        pass &= check("SRGB RTV: draw executes", run(&sj, fin), 1);
        pass &= check("SRGB RTV: pixels readable", probe(rt, xy, 8, px) == 0, 1);
        int good = 1, linear_matches = 1;
        for (int i = 0; i < 8; ++i) {
            const float fx = (float)pts[i][0] + 0.5f, fy = (float)pts[i][1] + 0.5f;
            unsigned want, unencoded;
            if (fx < 8 || fx > 24 || fy < 8 || fy > 24) {
                want = unencoded = 0xffff0000;
            } else {
                const float b = (fx - 8) / 16, a = (fy - 8) / 16;
                const float r = (1 - a) * 0.2f, g = (a - b) * 0.4f, bl = b * 0.6f;
                want = (unsigned)srgb_encode_(r) | ((unsigned)srgb_encode_(g < 0 ? 0 : g) << 8) |
                       ((unsigned)srgb_encode_(bl) << 16) | (255u << 24);
                unencoded = (unsigned)unorm(r) | ((unsigned)unorm(g) << 8) | ((unsigned)unorm(bl) << 16) | (255u << 24);
                if (near_(px[i], unencoded)) linear_matches &= 1; else linear_matches = 0;
            }
#ifdef RDNA_CONTROL_WRONG_CB
            if (i == 4) want ^= 0x00404040;
#endif
            if (!near_(px[i], want)) {
                put("srgb pixel mismatch at index "); put_int(i); put(" got "); put_int((long)px[i]); put(" want "); put_int((long)want); put("\n");
                good = 0;
            }
        }
        pass &= check("SRGB RTV: inside, the sRGB encoding of the shader output; outside, the clear", good, 1);
        pass &= check("SRGB RTV: control: the unencoded values do not match", !linear_matches, 1);
        for (int k = 0; k < 3; ++k) vtx[k] = saved_vtx[k];
        for (int k = 0; k < 64; ++k) cb[k] = saved_cb[k];
        for (int k = 0; k < 4; ++k) table[k] = saved_table[k];
    }

    /* Present through the console queue call (slot 32): count, entries of 0x48 bytes whose third
     * qword points at a plane description starting with the resource. The window is the process's
     * own; the center of the swapchain must be the rectangle drawn just before. */
    {
        typedef unsigned (*last_fn)(unsigned*);
        typedef int (*present_fn)(object*, unsigned, const unsigned long long*, const void*);
        typedef void* (*window_fn)(DWORD, const unsigned short*, const unsigned short*, DWORD, int, int,
                                   int, int, void*, void*, void*, void*);
        typedef int (*destroy_fn)(void*);
        last_fn last = (last_fn)GetProcAddress(dll, "XRuntimeLastPresent");
        void* user32 = LoadLibraryW(L"user32.dll");
        window_fn create_window = (window_fn)GetProcAddress(user32, "CreateWindowExW");
        destroy_fn destroy_window = (destroy_fn)GetProcAddress(user32, "DestroyWindow");
        if (!last || !create_window || !destroy_window) finish(0, 0);
        unsigned long long plane[2] = {(unsigned long long)rt, 0};
        unsigned long long entry[9] = {1, 1, (unsigned long long)plane};
        job pj = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}};
        pass &= check("frame to present is drawn", run(&pj, fin), 1);
        pass &= check("frame readable", probe(rt, a_xy, 8, px) == 0, 1);
        unsigned sample = 0;
        const unsigned before = last(&sample);
        ((present_fn)SLOT(queue, 32))(queue, 1, entry, 0);
        pass &= check("no window: nothing presented", last(&sample) == before, 1);
        void* window = create_window(0, L"STATIC", L"rdna present", 0x90000000u /* popup, visible */,
                                     0, 0, 128, 128, 0, 0, 0, 0);
        pass &= check("window created", window != 0, 1);
        ((present_fn)SLOT(queue, 32))(queue, 1, entry, 0);
        pass &= check("render target presented", last(&sample) == before + 1, 1);
        put("presented center "); put_int((long)sample); put("\n");
        pass &= check("swapchain center shows the drawn rectangle, not the clear color",
                      near_(sample, px[6]) && !near_(sample, px[0]), 1);
        /* Past the first three presents the presenter no longer waits: samples arrive when a
         * slot retires. After 8 more presents and a flush, the newest sample is the last
         * present's and still shows the rectangle (the source stayed alive in flight). */
        {
            typedef void (*info_fn)(unsigned long long*);
            typedef unsigned (*flush_fn)(void);
            info_fn info = (info_fn)GetProcAddress(dll, "XRuntimePresentInfo");
            flush_fn flush = (flush_fn)GetProcAddress(dll, "XRuntimePresentFlush");
            if (!info || !flush) finish(0, 0);
            unsigned long long b4[4] = {0}, af[4] = {0};
            info(b4);
            for (int k = 0; k < 8; ++k)
                ((present_fn)SLOT(queue, 32))(queue, 1, entry, 0);
            const unsigned flushed = flush();
            info(af);
            pass &= check("8 asynchronous presents submitted, one swapchain",
                          af[0] == b4[0] + 8 && af[1] == b4[1], 1);
            pass &= check("flushed sample is the newest present's", af[2] == af[0], 1);
            pass &= check("asynchronous present shows the drawn rectangle",
                          near_(flushed, px[6]) && !near_(flushed, px[0]), 1);
            pass &= check("present count includes the asynchronous ones",
                          last(&sample) == before + 9, 1);
        }
        unsigned long long junk_plane[2] = {(unsigned long long)queue, 0};
        unsigned long long junk[9] = {2, 1, (unsigned long long)junk_plane};
        ((present_fn)SLOT(queue, 32))(queue, 1, junk, 0);
        pass &= check("a plane that is not a resource is not presented", last(&sample) == before + 9, 1);
        destroy_window(window);
    }
    finish(1, pass);
}
