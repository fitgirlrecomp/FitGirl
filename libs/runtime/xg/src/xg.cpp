// xg_xs.dll: the console's texture memory layout library (XG). A system DLL on the console (not
// in the package); the title imports XGSuggestSwizzleMode and XGCreateTextureComputer.
//
// XGSuggestSwizzleMode(const D3D12_RESOURCE_DESC* desc, uint32_t flags, uint32_t* layout) ->
// HRESULT. Evidence: the title's resource-desc builder (exe+0x144ecc940) calls it with layout =
// &desc->Layout (desc + 0x2c) and flags 0, and keeps the result in the desc it then passes to
// the device; elsewhere it writes the console layout values 0x102 and 0x105 there itself, so
// the values are console D3D12 texture layouts (0x100 + an AMD swizzle mode: ASSUMED).
// Behaviour here (ASSUMED, temporary): the value the caller left in *layout is kept, or 0x102
// when it is 0; nothing in the compatibility layer interprets the layout yet (host textures are
// separate images). This must become consistent with XGCreateTextureComputer once the title
// shows how it uses that (texture data placement), i.e. a real layout model (AMD addrlib).
//
// XGCreateTextureComputer(const D3D12_RESOURCE_DESC* desc, XGTextureAddressComputer** out) ->
// HRESULT. The title (exe+0x1416f7100) creates one per texture it fills, then for every mip and
// array slice calls method 8 (vtable +0x40) as
//   (this, void* resource_memory, plane 0, subresource = mip + slice * mips, const void* src,
//    uint32 src_row_pitch, uint32 x)
// with linear source data; x is the source slice pitch (first call: row pitch 0x100, 0x80 rows,
// x = 0x8000). Here the data is copied into the layer's linear layout (rt/texture_layout.hpp),
// the layout d3d12_xs reads back, instead of the console's AMD tiling.
//
// Method 10 (vtable +0x50): the computer's form of D3D12 GetResourceTiling, as the title calls it
// (exe+0x140344283, boot s12): (this, UINT* numTiles, D3D12_PACKED_MIP_INFO*, D3D12_TILE_SHAPE*,
// UINT* numSubresourceTilings (in: 16), UINT firstSubresourceTiling (0),
// D3D12_SUBRESOURCE_TILING*); the title reads the packed-mip counts and every tiling entry.
// Answered with the public D3D12 rules (rt/texture_tiling.hpp: 64 KiB tiles, standard shapes;
// which mips are packed is implementation-defined, so that part is a hypothesis) in the console's
// tile order, smallest mips first: the title builds its streaming level table from the start tiles
// (exe+0x1403441f0) and reads its packs with it (tools/ttdb-resource-sizes). LIMITATION:
// this layer stores textures linearly, so a tile index is not a rectangle of that memory: a
// tiled texture's contents placed by tile cannot be sampled correctly yet.
// Method 6 (vtable +0x30): GetTexelElementOffsetBytes, as the title calls it (exe+0x145151e7d,
// boot vulkan combined-diag-headless: the stop after d3d12_xs slot 62): (this, plane 0, mip,
// UINT64 x, UINT y, UINT z_or_slice, UINT sample 0, 0) -> UINT64 byte offset, which the title adds
// to the resource's memory. Its fallback for other layouts (exe+0x145151db8) computes the same by
// hand, x and y in texels (>> 2 for BC blocks). Answered in the layer's linear layout, the one
// CopyIntoSubresource writes and d3d12_xs reads. Offsets it cannot describe (another plane, MSAA,
// a mip or slice out of range) stop with a diagnostic instead of letting the title write elsewhere.
// The computer is NOT a COM object (no QueryInterface): every title site releases it through
// slot 1 (vtable +0x8: exe+0x14034428d after GetResourceTiling, exe+0x1416f7233 after
// CopyIntoSubresource, exe+0x145121a8f after GetResourceLayout), and slot 2 is a method.
// Slot 0 = AddRef is ASSUMED from the XDK header order (AddRef, Release, GetResourceLayout, ...),
// which slots 1 and 2 match; no title call of slot 0 has been seen.
// Method 2 (vtable +0x10): GetResourceLayout(this, XG_RESOURCE_LAYOUT*), result not checked.
// Two title sites: the texture lock (exe+0x145121a84, under exe+0x144db7900 -> 0x145121690 for
// textures with flags & 0x1f80 == 0x980) and the readback object (exe+0x140979c9f). Both hand it
// a stack buffer of 0x1b40 bytes (each frame ends exactly at layout + 0x1b40) and read:
// plane[0] + 0x10 (multiplied by the array slice), and for a mip SizeBytes (+0x00), OffsetBytes
// (+0x08), Slice2DSizeBytes (+0x10) and PitchBytes (+0x1c). Before this the slot was our Release:
// the computer was freed (and then "released" again through slot 1 = our AddRef on the freed
// block) and the layout stayed uninitialized stack. The lock returned that garbage as the row
// pitch; boot t11 crashed in exe+0x143259290 dividing it into a row stride of 0xfe00000 floats
// (pitch 0x3f800000, i.e. the bits of 1.0f). The title's video player reads it too (Bink plane
// pointers and pitches, Vulkan's boots c11-c23). Answered in the layer's linear layout, the one
// CopyIntoSubresource writes, GetTexelElementOffsetBytes describes and d3d12_xs reads
// (rt/xg_layout.hpp, with the fields each site reads).
// Method 9 (vtable +0x48): CopyFromSubresource, method 8's inverse (see below).
// Other methods are diagnostic slots.
#include <rt/com.hpp>
#include <rt/diag.hpp>
#include <rt/texture_layout.hpp>
#include <rt/texture_tiling.hpp>
#include <rt/xg_layout.hpp>

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}

using rt::Line;
using HRESULT = int32_t;

namespace {

struct ResourceDesc { // D3D12_RESOURCE_DESC, 56 bytes
    uint32_t dimension;
    uint64_t alignment;
    uint64_t width;
    uint32_t height;
    uint16_t depth_or_array_size;
    uint16_t mip_levels;
    uint32_t format;
    uint32_t sample_count;
    uint32_t sample_quality;
    uint32_t layout;
    uint32_t flags;
};
static_assert(sizeof(ResourceDesc) == 56);

constexpr HRESULT kOk = 0, kPointer = static_cast<HRESULT>(0x80004003),
                  kInvalidArg = static_cast<HRESULT>(0x80070057),
                  kOutOfMemory = static_cast<HRESULT>(0x8007000E);
constexpr rt::Guid kComputerIid = rt::guid("00000000-0000-0000-0000-000000000000"); // unknown

constinit void* g_vt_computer[rt::com::kSlots] = {};

struct Computer {
    rt::com::Object header;
    uint32_t refs;
    rt::TextureShape shape;
};

uint32_t computer_add_ref(Computer* c) {
    return __atomic_add_fetch(&c->refs, 1, __ATOMIC_RELAXED);
}
uint32_t computer_release(Computer* c) {
    const uint32_t left = __atomic_sub_fetch(&c->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0)
        HeapFree(GetProcessHeap(), 0, c);
    return left;
}

// Method 2: GetResourceLayout(this, XG_RESOURCE_LAYOUT* out) -> HRESULT (rt/xg_layout.hpp). The
// title's video player (exe+0x145121980) calls slot 2 with a 0x1b40-byte buffer and copies
// plane 0 (0x6c8 bytes at +0x18); the per-mip offset and row pitch it reads there become the Bink decoder's
// plane pointers and pitches. Slot 2 used to be Release (COM order): the call freed the computer,
// the title's following slot 1 call AddRef'ed freed memory, and the buffer stayed uninitialised
// (Bink got BufferPitch 0 and a misaligned plane, boots c11/c21).
HRESULT computer_resource_layout(Computer* c, uint8_t* out) {
    if (out == nullptr)
        return kPointer;
    const bool ok = rt::xg_resource_layout(c->shape, out);
    uint64_t slice_stride = 0; // plane 0 + 0x10, the lock's array-slice stride
    if (ok)
        __builtin_memcpy(&slice_stride, out + rt::kXgPlaneBase + 0x10, sizeof slice_stride);
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 32) || !ok)
        Line()
            .str("xg_xs.dll: GetResourceLayout #")
            .dec(n)
            .kv("dim", c->shape.dimension)
            .kv("width", c->shape.width)
            .kv("height", c->shape.height)
            .kv("depth_or_array", c->shape.depth_or_array_size)
            .kv("mips", c->shape.mip_levels)
            .kv("format", c->shape.format)
            .kv("mip0_pitch", ok ? static_cast<uint32_t>(out[0x6c] | out[0x6d] << 8 | out[0x6e] << 16 | out[0x6f] << 24) : 0u)
            .kv("slice_stride", slice_stride)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .str(ok ? "" : " (not describable: stop)")
            .emit();
    if (!ok)
        rt::stub("xg_xs.dll", "GetResourceLayout (depth format, more than 15 mips or no layout)",
                 __builtin_return_address(0), c->shape.dimension, c->shape.format, c->shape.mip_levels, 0);
    return kOk;
}

// Method 8: copy one subresource of linear source data into the layer's layout.
HRESULT computer_copy_into_subresource(Computer* c, void* memory, uint32_t plane, uint32_t subresource,
                                       const void* src, uint32_t src_row_pitch, uint32_t x) {
    rt::SubresourceLayout l{};
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    // Depth-stencil data is not stored in the linear layout (depth lives in Vulkan images, and
    // the size reported for depth formats counts separate depth and stencil planes, which the
    // linear layout of their DXGI element size can exceed): refused.
    const bool ok = memory != nullptr && src != nullptr && plane == 0 &&
                    rt::depth_planes(c->shape.format).depth_bytes == 0 &&
                    rt::subresource_layout(c->shape, subresource, &l) && src_row_pitch >= l.row_bytes;
    if (rt::should_log(n, 32) || !ok)
        Line()
            .str("xg_xs.dll: CopyIntoSubresource #")
            .dec(n)
            .kv("memory", reinterpret_cast<uint64_t>(memory))
            .kv("plane", plane)
            .kv("subresource", subresource)
            .kv("src_row_pitch", src_row_pitch)
            .kv("x", x)
            .kv("rows", l.rows)
            .kv("row_bytes", l.row_bytes)
            .kv("depth", l.depth)
            .kv("offset", l.offset)
            .str(ok ? "" : " REFUSED")
            .emit();
    if (!ok)
        return kInvalidArg;
    // Source depth slices: x is used as the source slice pitch only when it can be one.
    const uint64_t src_slice = l.depth > 1 && x >= uint64_t{src_row_pitch} * l.rows
                                   ? x
                                   : uint64_t{src_row_pitch} * l.rows;
    auto* dst = static_cast<uint8_t*>(memory) + l.offset;
    const auto* s = static_cast<const uint8_t*>(src);
    for (uint32_t z = 0; z < l.depth; ++z)
        for (uint32_t y = 0; y < l.rows; ++y)
            __builtin_memcpy(dst + z * l.slice_pitch + uint64_t{y} * l.row_pitch,
                             s + z * src_slice + uint64_t{y} * src_row_pitch, l.row_bytes);
    return kOk;
}

// Method 9: CopyFromSubresource, the inverse of method 8: one subresource of the layer's layout at
// `memory` into linear rows at `dst`. The title's readback object (exe+0x140979e30, boot m1h at
// 376 s, 74 s after the legal terms) calls it as (this, dst, plane 0, subresource, 0, memory,
// row pitch, slice pitch) on the CPU block slot 62 copied the resource into, and when its own
// pitches differ from the computer's it copies into a temporary block first and then row by row
// itself. The fifth argument (0 in both title calls) is not known: anything else is refused.
HRESULT computer_copy_from_subresource(Computer* c, void* dst, uint32_t plane, uint32_t subresource,
                                       uint32_t unknown, const void* memory, uint32_t dst_row_pitch,
                                       uint32_t dst_slice_pitch) {
    rt::SubresourceLayout l{};
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    const bool ok = dst != nullptr && memory != nullptr && plane == 0 && unknown == 0 &&
                    rt::depth_planes(c->shape.format).depth_bytes == 0 &&
                    rt::subresource_layout(c->shape, subresource, &l) && dst_row_pitch >= l.row_bytes &&
                    (l.depth <= 1 || dst_slice_pitch >= uint64_t{dst_row_pitch} * l.rows);
    if (rt::should_log(n, 32) || !ok)
        Line()
            .str("xg_xs.dll: CopyFromSubresource #")
            .dec(n)
            .kv("dst", reinterpret_cast<uint64_t>(dst))
            .kv("plane", plane)
            .kv("subresource", subresource)
            .kv("unknown", unknown)
            .kv("memory", reinterpret_cast<uint64_t>(memory))
            .kv("dst_row_pitch", dst_row_pitch)
            .kv("dst_slice_pitch", dst_slice_pitch)
            .kv("format", c->shape.format)
            .kv("width", c->shape.width)
            .kv("height", c->shape.height)
            .kv("rows", l.rows)
            .kv("row_bytes", l.row_bytes)
            .kv("depth", l.depth)
            .kv("offset", l.offset)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .str(ok ? "" : " REFUSED")
            .emit();
    if (!ok)
        return kInvalidArg;
    const auto* src = static_cast<const uint8_t*>(memory) + l.offset;
    auto* d = static_cast<uint8_t*>(dst);
    for (uint32_t z = 0; z < l.depth; ++z)
        for (uint32_t y = 0; y < l.rows; ++y)
            __builtin_memcpy(d + z * uint64_t{dst_slice_pitch} + uint64_t{y} * dst_row_pitch,
                             src + z * l.slice_pitch + uint64_t{y} * l.row_pitch, l.row_bytes);
    return kOk;
}

uint64_t computer_texel_offset(Computer* c, uint32_t plane, uint32_t mip, uint64_t x, uint32_t y,
                               uint32_t z_or_slice, uint32_t sample) {
    const bool is_3d = c->shape.dimension == 4;
    const uint32_t mips = rt::mip_count(c->shape);
    const rt::FormatInfo f = rt::format_info(c->shape.format);
    rt::SubresourceLayout l{};
    const bool ok = plane == 0 && sample == 0 && mip < mips && f.bytes != 0 &&
                    rt::subresource_layout(c->shape, mip + (is_3d ? 0 : z_or_slice * mips), &l) &&
                    (!is_3d || z_or_slice < l.depth) && y / f.block < l.rows &&
                    (x / f.block) * f.bytes < l.row_bytes;
    const uint64_t offset = !ok ? 0
                                : l.offset + (is_3d ? z_or_slice * l.slice_pitch : 0) +
                                      uint64_t{y / f.block} * l.row_pitch + (x / f.block) * f.bytes;
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 32) || !ok)
        Line()
            .str("xg_xs.dll: GetTexelElementOffsetBytes #")
            .dec(n)
            .kv("plane", plane)
            .kv("mip", mip)
            .kv("x", x)
            .kv("y", y)
            .kv("z_or_slice", z_or_slice)
            .kv("sample", sample)
            .kv("offset", offset)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .str(ok ? "" : " (not describable: stop)")
            .emit();
    if (!ok)
        rt::stub("xg_xs.dll", "GetTexelElementOffsetBytes (texel not in the layer's layout)",
                 __builtin_return_address(0), plane, mip, x, z_or_slice);
    return offset;
}

HRESULT computer_resource_tiling(Computer* c, uint32_t* num_tiles, rt::PackedMipInfo* packed,
                                 rt::TileShape* shape, uint32_t* num_tilings, uint32_t first,
                                 rt::SubresourceTiling* tilings) {
    rt::ResourceTiling r{};
    const bool ok = rt::resource_tiling(c->shape, &r);
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 32) || !ok)
        Line()
            .str("xg_xs.dll: GetResourceTiling #")
            .dec(n)
            .kv("dim", c->shape.dimension)
            .kv("width", c->shape.width)
            .kv("height", c->shape.height)
            .kv("depth_or_array", c->shape.depth_or_array_size)
            .kv("mips", c->shape.mip_levels)
            .kv("format", c->shape.format)
            .kv("tiles", r.total_tiles)
            .kv("standard_mips", r.packed.standard_mips)
            .kv("packed_mips", r.packed.packed_mips)
            .kv("packed_tiles", r.packed.tiles_for_packed_mips)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .str(ok ? "" : " (not describable: stop)")
            .emit();
    if (!ok)
        rt::stub("xg_xs.dll", "GetResourceTiling (format or dimension not described)",
                 __builtin_return_address(0), c->shape.dimension, c->shape.format, 0, 0);
    if (num_tiles != nullptr)
        *num_tiles = r.total_tiles;
    if (packed != nullptr)
        *packed = r.packed;
    if (shape != nullptr)
        *shape = r.shape;
    if (num_tilings != nullptr) {
        const uint32_t subresources = r.mips * r.slices;
        uint32_t written = 0;
        for (uint32_t i = 0; tilings != nullptr && i < *num_tilings && first + i < subresources; ++i, ++written)
            rt::subresource_tiling(c->shape, r, first + i, &tilings[i]);
        *num_tilings = written;
    }
    return kOk;
}

} // namespace

extern "C" {

rt::BOOL __stdcall _DllMainCRTStartup(void*, rt::DWORD, void*) {
    return 1;
}

HRESULT XGSuggestSwizzleMode(const ResourceDesc* desc, uint32_t flags, uint32_t* layout) {
    if (desc == nullptr || layout == nullptr)
        return kPointer;
    const uint32_t in = *layout;
    if (in == 0)
        *layout = 0x102;
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 32))
        Line()
            .str("xg_xs.dll: XGSuggestSwizzleMode")
            .kv("dim", desc->dimension)
            .kv("width", desc->width)
            .kv("height", desc->height)
            .kv("depth_or_array", desc->depth_or_array_size)
            .kv("mips", desc->mip_levels)
            .kv("format", desc->format)
            .kv("samples", desc->sample_count)
            .kv("desc_layout", desc->layout)
            .kv("flags_in_desc", desc->flags)
            .kv("flags", flags)
            .kv("layout_in", in)
            .kv("layout_out", *layout)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
    return kOk;
}

HRESULT XGCreateTextureComputer(const ResourceDesc* desc, void** out) {
    if (desc == nullptr || out == nullptr)
        return kPointer;
    *out = nullptr;
    const rt::TextureShape shape{desc->dimension, desc->width, desc->height, desc->depth_or_array_size,
                                 desc->mip_levels, desc->format};
    const uint64_t bytes = rt::layout_bytes(shape);
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 32) || bytes == 0)
        Line()
            .str("xg_xs.dll: XGCreateTextureComputer #")
            .dec(n)
            .kv("dim", desc->dimension)
            .kv("width", desc->width)
            .kv("height", desc->height)
            .kv("depth_or_array", desc->depth_or_array_size)
            .kv("mips", desc->mip_levels)
            .kv("format", desc->format)
            .kv("layout", desc->layout)
            .kv("linear_bytes", bytes)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
    if (bytes == 0)
        return kInvalidArg; // unknown format or not a texture
    if (desc->sample_count > 1) {
        // The linear layout has no sample dimension; MSAA data is not uploaded through XG.
        Line()
            .str("xg_xs.dll: XGCreateTextureComputer: multisampled texture refused")
            .kv("samples", desc->sample_count)
            .emit();
        return kInvalidArg;
    }
    auto* c = static_cast<Computer*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Computer)));
    if (c == nullptr)
        return kOutOfMemory;
    static constinit uint32_t once = 0;
    rt::com::init_vtable_once(g_vt_computer, &once, [](void**) {
        // Console order (no QueryInterface): 0 AddRef, 1 Release (the title releases a
        // computer through slot 1 after CopyIntoSubresource, exe+0x1416f7233), 2 GetResourceLayout.
        g_vt_computer[0] = reinterpret_cast<void*>(&computer_add_ref);
        g_vt_computer[1] = reinterpret_cast<void*>(&computer_release);
        g_vt_computer[2] = reinterpret_cast<void*>(&computer_resource_layout);
        g_vt_computer[6] = reinterpret_cast<void*>(&computer_texel_offset);
        g_vt_computer[8] = reinterpret_cast<void*>(&computer_copy_into_subresource);
        g_vt_computer[9] = reinterpret_cast<void*>(&computer_copy_from_subresource);
        g_vt_computer[10] = reinterpret_cast<void*>(&computer_resource_tiling);
    });
    *c = Computer{{g_vt_computer, "xg_xs.dll", "XGTextureAddressComputer", &kComputerIid}, 1, shape};
    *out = c;
    return kOk;
}

} // extern "C"
