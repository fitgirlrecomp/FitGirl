// D3D12 objects of d3d12_xs.dll other than the device (one .cpp per object kind).
#pragma once
#include <rt/texture_layout.hpp>

#include <stdint.h>

#include <rt/com.hpp>

#include "vk_backend.hpp"

namespace d3d {

using rt::com::HRESULT;
using rt::com::Object;

// The device object, for GetDevice on child objects.
Object* device();

// ID3D12CommandAllocator over a VkCommandPool (allocator.cpp). The layout is shared because the
// command lists (next) allocate their command buffers from it.
struct CommandAllocator {
    Object header;
    uint32_t type; // D3D12_COMMAND_LIST_TYPE
    VkCommandPool pool;
    uint32_t refs;
    uint32_t recording_count;
    uint64_t last_submission;
    uint64_t generation; // Reset invalidates previously closed recordings
    // Command buffers handed out since the last Reset: [0, used) are in use, [used, count) are
    // reset and reusable. Reset makes them all reusable (D3D12: only after the GPU is done).
    VkCommandBuffer* buffers;
    uint32_t count, capacity, used;
    // Console slot 9 (allocator.cpp): the title's memory callback and its context, recorded only.
    void* memory_callback;
    void* memory_context;
    // Console list slot 148 (allocator.cpp allocator_transient): memory handed out from the
    // allocator, valid until its Reset (D3D12: only after the GPU is done) or release.
    struct TransientChunk* transient;
};
void allocator_setup();
// The next reusable command buffer of `a`, allocating one when none is left. Null on failure.
VkCommandBuffer allocator_take(CommandAllocator* a);
// Transient memory of the allocator's lists (console list slot 148): `bytes` aligned to `align`
// (a power of two up to 64 KiB), CPU address == GPU address; null when it cannot be had.
void* allocator_transient(CommandAllocator* a, uint64_t bytes, uint64_t align);
HRESULT create_command_allocator(uint32_t type, const void* riid, void** out);

// Console graphics command list (commandlist.cpp). The title's inlined code reads the list
// object directly: a put pointer at +0x18, limits from +0x20 (it compares put with +0x28 before
// writing a packet in place), flags around +0x140, and more state (verified at exe+0x56b13 and
// exe+0xbfe47; the region is said to run to about +0x960). That region stays zero, so every
// inline check fails and each command reaches the vtable as a call. Our own fields come after
// it.
inline constexpr unsigned kListConsoleArea = 0x1000;
struct CommandList {
    void** vtable;
    uint8_t console[kListConsoleArea - sizeof(void*)];
    // ours
    Object meta; // for the log (its vtable field is unused)
    CommandAllocator* allocator;
    VkCommandBuffer cb;
    uint32_t type;
    uint32_t refs;
    bool recording;
    struct Recording* ownership;
    // Compute state (commandlist.cpp): root signature layout, pipeline, and the push constant
    // block (root descriptors as device addresses, then root constants). A root descriptor whose
    // guest VA could not be translated is invalid until set again, and a dispatch needing it is
    // refused.
    const struct RootLayout* compute_root;
    const void* compute_pso;
    const void* compute_isa; // an ISA compute pipeline bound with SetPipelineState (not runnable yet)
    VkPipeline compute_pipeline;
    uint64_t root_valid; // bit per root parameter
    alignas(8) uint8_t push[256];
    // Bound shader-visible descriptor heaps (console slot 32, SetDescriptorHeaps): [0] CBV/SRV/UAV,
    // [1] sampler; null when none.
    const void* descriptor_heaps[2];
    uint64_t descriptor_tables[64];
    struct GraphicsState* graphics;
    struct RdnaState* rdna; // console graphics state and RDNA draw (rdna_draw.cpp)
};
void list_setup();
void rdna_setup(void** vtable);
void rdna_reset(CommandList* list);
void rdna_destroy(CommandList* list);
void rdna_pipeline_bound(CommandList* list, const void* final_pipeline);
bool graphics_bridge_pipeline_bound(const CommandList* list);
// Depth test state, as Vulkan values.
struct DepthState {
    uint32_t set, test, write, compare;
};
// Blend state of render target 0, as Vulkan values.
struct BlendState {
    uint32_t enable, src, dst, op, src_alpha, dst_alpha, alpha_op, write_mask;
};
// RT0 of a public D3D12_BLEND_DESC; false when a value is outside the supported subset (logic
// ops, alpha to coverage, dual-source factors, unknown enums).
bool blend_from_d3d12(const uint32_t* desc, BlendState* out);
// The state of a final pipeline (slot 55): a tag, then one public D3D12 description (layout a
// HYPOTHESIS consistent with every block observed, boot s11): 0 D3D12_DEPTH_STENCIL_DESC,
// 1 D3D12_RASTERIZER_DESC, 2 D3D12_BLEND_DESC. Null when supported, else the reason.
struct PipelineState {
    BlendState blend;
    DepthState depth;            // depth.set when the block is a depth-stencil description
    uint32_t cull_mode, front_face; // Vulkan values
};
const char* pipeline_state_from_block(const uint32_t* block, PipelineState* out);
// `count` blocks at the console's fixed stride (83 dwords), merged by tag (pipeline.cpp).
const char* pipeline_state_from_blocks(const uint32_t* blocks, uint32_t count, PipelineState* out);
bool set_pipeline_depth(void* final_pipeline, const DepthState& depth);
// xsh_rdna_node / xsh_rdna_texture (ABI 7).
struct ExprNode {
    uint32_t op;
    int32_t a, b, c, d;
    uint32_t imm;
};
struct TextureRef {
    int32_t image[8];
    int32_t sampler[4];
    uint32_t arrayed; // sampled as a 2D array (xshader ABI 9)
};
constexpr uint32_t kMaxTextures = 8;
// Reads one guest dword for the evaluator; non-zero on success.
using ReadDwordFn = int (*)(void* context, uint64_t address, uint32_t* out);
// The translator's evaluator; false when a value cannot be computed.
bool evaluate_descriptor(const ExprNode* nodes, uint32_t node_count, const int32_t* roots,
                         uint32_t root_count, const uint32_t* user, uint32_t user_count,
                         ReadDwordFn read, void* context, uint32_t* out);
// xsh_texture_view / xsh_sampler_state (ABI 6).
struct TextureView {
    uint64_t address;
    uint32_t format, texel_bytes, width, height;
    uint32_t swizzle[4];
    uint32_t levels;
    uint32_t layers, arrayed; // xshader ABI 9
    uint32_t depth, view_type; // xshader ABI 13 (describe_texture_view only): 3D slices; VkImageViewType
};
struct SamplerState {
    uint32_t mag_filter, min_filter, mipmap_mode;
    uint32_t address[3];
    float min_lod, max_lod, lod_bias;
    uint32_t base_level_only;
    float max_anisotropy; // xshader ABI 10: 1 = off
};
// The layer's linear layout of a sampled texture in guest memory; false for a format it lacks.
inline bool guest_texture_shape(const TextureView& view, rt::TextureShape* out) {
    // VkFormat -> a DXGI_FORMAT of the same element size and block (the layout only depends on
    // those) for the formats describe_texture returns.
    uint32_t dxgi = 0;
    switch (view.format) {
    case VK_FORMAT_R8_UNORM:
    case VK_FORMAT_R8_SNORM:
        dxgi = 61;
        break;
    case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R8G8_SNORM:
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R16_SNORM:
    case VK_FORMAT_R16_SFLOAT:
        dxgi = 56;
        break;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R16G16_SNORM:
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
        dxgi = 28;
        break;
    case VK_FORMAT_R16G16B16A16_UNORM:
    case VK_FORMAT_R16G16B16A16_SNORM:
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R32G32_SFLOAT:
        dxgi = 10;
        break;
    case VK_FORMAT_R32G32B32A32_SFLOAT: dxgi = 2; break;
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
    case VK_FORMAT_BC4_UNORM_BLOCK:
    case VK_FORMAT_BC4_SNORM_BLOCK:
        dxgi = 71;
        break;
    case VK_FORMAT_BC2_UNORM_BLOCK:
    case VK_FORMAT_BC2_SRGB_BLOCK:
    case VK_FORMAT_BC3_UNORM_BLOCK:
    case VK_FORMAT_BC3_SRGB_BLOCK:
    case VK_FORMAT_BC5_UNORM_BLOCK:
    case VK_FORMAT_BC5_SNORM_BLOCK:
    case VK_FORMAT_BC6H_UFLOAT_BLOCK:
    case VK_FORMAT_BC6H_SFLOAT_BLOCK:
    case VK_FORMAT_BC7_UNORM_BLOCK:
    case VK_FORMAT_BC7_SRGB_BLOCK:
        dxgi = 98;
        break;
    default: return false;
    }
    if (view.layers == 0 || view.layers > 0xffff)
        return false;
    // A 3D view (describe_texture_view, view_type VK_IMAGE_VIEW_TYPE_3D): one subresource per
    // level holding its depth slices, level 0 first.
    if (view.view_type == 2 /* VK_IMAGE_VIEW_TYPE_3D */) {
        if (view.layers != 1 || view.depth == 0 || view.depth > 0xffff)
            return false;
        *out = {4 /* TEXTURE3D */, view.width, view.height, static_cast<uint16_t>(view.depth),
                static_cast<uint16_t>(view.levels), dxgi};
        return true;
    }
    // Subresource i = layer * levels + level (D3D12 order), each at the next 256-byte multiple.
    *out = {3 /* TEXTURE2D */, view.width, view.height, static_cast<uint16_t>(view.layers),
            static_cast<uint16_t>(view.levels), dxgi};
    return true;
}
// The translator's decoders; false with the refused field in `message`.
bool describe_texture(const uint32_t* t_sharp, TextureView* out, char* message, uint32_t bytes);
// The ABI 13 description (xsh_describe_texture_sized): also 3D T#s (depth, view_type 2). The ABI 12
// describe_texture above keeps refusing 3D T#s and leaves depth / view_type unwritten.
bool describe_texture_view(const uint32_t* t_sharp, TextureView* out, char* message, uint32_t bytes);
bool describe_sampler(const uint32_t* s_sharp, SamplerState* out, char* message, uint32_t bytes);
// One RDNA2 draw (graphics.cpp): see the section comment there. `cache` is the caller's two
// pipeline slots (non-rect, rect list).
struct RdnaDraw {
    const uint32_t *vs, *ps;
    uint64_t vs_bytes, ps_bytes;
    uint32_t ps_textures;
    bool rect_list;
    bool strip;         // triangle strip (dynamic topology of the non-rect pipeline), else a list
    uint32_t gs_params; // rect list: count of vertex outputs (locations 0..n-1), 1..8
    uint32_t cull_mode, front_face; // VkCullModeFlags, VkFrontFace; rect lists are not culled
    BlendState blend;
    float blend_constants[4];
    DepthState depth;   // used only when depth_image != 0
    uint64_t depth_image;
    void* depth_owner;
    // The depth image's VkFormat (D32, D32S8 or D16) and the subresource its view selects (one
    // mip, one slice); a format with stencil is attached as stencil too (loaded and stored, no
    // stencil test).
    uint32_t depth_format, depth_mip, depth_layer;
    uint64_t image; // VkImage handle of the borrowed render target
    uint32_t format, width, height;
    void* owner;    // the resource that owns the image
    float viewport[6];
    int32_t scissor[4];
    alignas(4) uint8_t push[128];
    uint32_t vertex_count, instances, first_vertex, first_instance;
    // DrawIndexedInstanced: vertex_count is the index count, first_vertex the first index, and
    // vertex_offset the base vertex; the index buffer is the import holding the IA view.
    bool indexed;
    int32_t vertex_offset;
    uint64_t index_buffer, index_offset; // VkBuffer handle, byte offset
    uint32_t index_type;                 // VkIndexType
    void** cache;
    VkDescriptorSet* set_out; // receives the draw's texture set (may be null)
    // The pixel shader's textures (ps_textures of them). Each is either a render-target resource's
    // image (image != 0) or linear texels copied from guest memory when the list executes.
    // A piece of a gathered texture: `bytes` from (VkBuffer `buffer`, `offset`), in order.
    struct GatherRun {
        uint64_t buffer, offset, bytes;
    };
    struct Texture {
        uint64_t image, buffer, offset;
        void* owner;
        bool null_texture; // an all-zero T#: a 1x1 view whose swizzle is all zero, no texel copy
        TextureView view;
        SamplerState sampler;
        // Guest texels behind a GPU page mapping whose pool pages are not consecutive: the
        // pieces are copied into one staging buffer before the image copy (buffer / offset then
        // unused). Heap-allocated by resolve_texture; freed with texture_gather_free.
        GatherRun* gather;
        uint32_t gather_count;
        uint64_t gather_bytes;
        // The console's tiled layout (T# SW_MODE, rt/texture_swizzle.hpp), 0 when linear: the texel
        // copy detiles (graphics.cpp). tiled_mips: the resource's mip count (T# MAX_MIP + 1).
        uint32_t sw_mode, tiled_mips;
    } textures[kMaxTextures];
};
// Writes `count` textures into a draw's set, recording any texel copies into `cb`; every object
// is held by the list's recording.
bool graphics_write_textures(CommandList* list, VkCommandBuffer cb, VkDescriptorSet set,
                             const RdnaDraw::Texture* textures, uint32_t count);
// A begun command buffer owned by the list's recording, to run before the list; null on failure.
VkCommandBuffer graphics_prologue(CommandList* list);
// Re-evaluates the textured draws of a closed list at submission: D3D12 allows descriptors to
// change until then. Returns a command buffer to submit before the list, or null when none.
VkCommandBuffer rdna_refresh_descriptors(CommandList* list);
bool graphics_rdna_draw(CommandList* list, const RdnaDraw& draw);
bool graphics_rdna_draw_immediate(const RdnaDraw& draw, uint32_t mode); // diagnostic: execute now and wait
void graphics_release_pipeline(void* gpu);
void* graphics_wrap_borrowed_image(void* owner, uint64_t image, uint32_t format, uint32_t width,
                                   uint32_t height);
// The final graphics pipeline object, for SetPipelineState (pipeline.cpp); false for any other.
bool is_final_graphics_pipeline(const void* pso);
// One 0x41 record of a graphics stage's metadata blob (pipeline.cpp parse_graphics_records):
// kind 0x300 SRV, 0x302 CBV, 0x303 UAV (descriptors at a dword offset of the table whose address
// the user SGPR `sgpr` receives from root parameter `param`), or 0x2 (a root constant of `param`
// in `sgpr`: the UI shaders' sampler index).
struct GfxRecord {
    uint32_t kind, offset, param, sgpr, dwords;
};
constexpr uint32_t kGfxMaxRecords = 8;
struct FinalStages {
    const uint32_t *vs, *ps;
    // Metadata records per stage ([0] PS, [1] VS); records_ok false when either blob is absent or
    // not in the observed layout (callers then keep their older assumptions).
    GfxRecord records[2][kGfxMaxRecords];
    uint32_t record_count[2];
    bool records_ok;
    uint64_t vs_bytes, ps_bytes;
    uint32_t ps_textures, ps_smooth, ps_flat, vs_params;
    uint32_t vs_user_reads, ps_user_reads; // user SGPRs each stage reads before writing (mask)
    const TextureRef* ps_texture_refs; // ps_textures entries
    // MIMG dim of the instructions sampling each pair (xsh_rdna_texture.dim): 1 2D, 2 3D, 5 2D
    // array (TextureRef.arrayed is dim 5). A 3D pair needs a VK_IMAGE_VIEW_TYPE_3D binding.
    const uint32_t* ps_texture_dims;
    const ExprNode* ps_nodes;
    uint32_t ps_node_count;
    BlendState blend;
    bool blend_ok; // false: the pipeline's state is not supported (state_refusal says why)
    const char* state_refusal;
    DepthState depth;
    uint32_t cull_mode, front_face; // VkCullModeFlags, VkFrontFace (rasterizer state)
    void** cache; // two pipeline slots owned by the final pipeline
};
// The translated stages of a final graphics pipeline (translating them on first use); false when
// either stage did not translate.
bool final_pipeline_stages(const void* pso, FinalStages* out);
bool final_pipeline_isa(const void* pso, uint32_t k, const uint8_t** code, uint64_t* bytes, uint64_t* hash);
void graphics_reset(CommandList* list);
bool graphics_pipeline_known(const void* pipeline);
bool graphics_try_set_pipeline(CommandList* list, const void* pipeline);
bool graphics_pipeline_attach_root(void* pipeline, void* root);
bool graphics_root_contract(const void* root);
HRESULT create_graphics_stream(const void* desc, const void* riid, void** out);
void graphics_viewports(CommandList*, uint32_t, const void*);
void graphics_scissors(CommandList*, uint32_t, const void*);
void graphics_topology(CommandList*, uint32_t);
void graphics_destroy(CommandList* list);
void graphics_close(CommandList* list);
bool graphics_active(const CommandList* list);
void graphics_draw(CommandList*, uint32_t, uint32_t, uint32_t, uint32_t);
void graphics_draw_indexed(CommandList*, uint32_t, uint32_t, uint32_t, int32_t, uint32_t);
HRESULT create_command_list(const void* desc, CommandAllocator* allocator, void* pso,
                            const void* riid, void** out);

// D3D12_RESOURCE_DESC (public d3d12.h), 56 bytes.
struct ResourceDesc {
    uint32_t dimension; // 1 BUFFER, 2/3/4 TEXTURE1D/2D/3D
    uint64_t alignment;
    uint64_t width;
    uint32_t height;
    uint16_t depth_or_array_size;
    uint16_t mip_levels;
    uint32_t format; // DXGI_FORMAT
    uint32_t sample_count;
    uint32_t sample_quality;
    uint32_t layout;
    uint32_t flags;
};
static_assert(sizeof(ResourceDesc) == 56);

// Resources placed at a title address (resource.cpp).
// The Vulkan buffer that shows a buffer resource to the GPU (its title memory imported on first
// use) and the offset of the resource inside it. False when the resource cannot be backed yet.
bool resource_vk_buffer(void* resource, VkBuffer* buffer, uint64_t* offset);
// Guest GPU VA -> device address for [va, va + bytes) when one import holds it all (resource.cpp,
// rt/va_table.hpp); imports the live buffer resource holding `va` on first use.
bool va_to_device(uint64_t va, uint64_t bytes, uint64_t* device, struct Recording* ownership = nullptr);
// Device address of the VA table's first level (for shaders), 0 when unavailable.
uint64_t va_table_device_address();
bool retain_gpu_allocations(struct Recording* recording);
// A temporary owning lease for synchronous Vulkan operations outside a command-list recording.
bool acquire_buffer_range(uint64_t va, uint64_t bytes, VkBuffer* buffer, uint64_t* offset, Object** owner);
// The title address and desc of one of our resources; false for anything else.
bool resource_info(const void* resource, uint64_t* address, ResourceDesc* desc);
void resource_setup();

// Texture resources backed by a device-local VkImage (resource.cpp). The image is created on
// first request, stays in VK_IMAGE_LAYOUT_GENERAL for its whole life (one layout, so the
// guest's layout transitions need no translation yet; correct but not optimal), and holds NO
// copy of the title's memory: the guest's linear layout (xg_xs.dll) and this image are
// separate storage until a resource's contents are exchanged explicitly.
// DXGI_FORMAT -> the VkFormat of this layer's images (VK_FORMAT_UNDEFINED when it has none).
VkFormat dxgi_vk_format(uint32_t dxgi);
struct ImageRef {
    VkImage image;
    VkFormat format;
    uint32_t width, height, mips, layers;
};
// False when `resource` is not one of our 2D textures, or its format/sample count has no
// mapping yet (logged once per resource).
// Presents the contents of a render-target resource into a window of this process (queue
// present). False when nothing was shown. D3D12XS_PRESENT=0 disables it.
bool present_render_target(const void* resource);
bool resource_image(const void* resource, ImageRef* out);
// The aspects of the depth-stencil formats resource images take (resource.cpp: DXGI 39/40 D32,
// 19/20 D32S8, 53/55 D16); 0 for every other format.
inline VkImageAspectFlags depth_stencil_aspects(VkFormat f) {
    switch (f) {
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D16_UNORM: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return 0;
    }
}
// The render-target resource whose memory starts at `address` and whose image holds its contents
// (it has been used as a target), with a reference added; null when none.
void* resource_rendered_at(uint64_t address, ImageRef* out);
bool resource_probe_pixels(const void* resource, const uint32_t* xy, uint32_t count, uint32_t* rgba);
bool resource_probe_depth(const void* resource, const uint32_t* xy, uint32_t count, uint32_t mip,
                          uint32_t layer, uint32_t* depth, uint32_t* stencil);
bool va_import_guest(uint64_t va, uint64_t bytes, struct Recording* recording);
// GPU-only page mappings (queue slot 31) as aliases in the CPU view of a registered page pool
// (device slot 74; resource.cpp, rt/page_alias.hpp). va_to_device, va_to_buffer and
// va_import_guest fall back to the alias of a GPU address that has no CPU mapping of its own.
bool gpu_alias_map(uint64_t pool, uint64_t pool_page, uint64_t va, uint64_t pages);
void gpu_alias_unmap(uint64_t va, uint64_t pages);
bool gpu_alias_resolve(uint64_t va, uint64_t bytes, uint64_t* cpu);
// The first run of [va, va + bytes) whose GPU pages map consecutive pool pages (CPU address and
// length); false when va's page has no GPU mapping (rt::PageAliasTable::run).
bool gpu_alias_run(uint64_t va, uint64_t bytes, uint64_t* cpu, uint64_t* run_bytes);
bool allocation_overlaps(uint64_t va, uint64_t bytes);
bool resource_is_live(const void* p); // diagnostics only (no lock)
void crash_diag_setup();
void note_present(); // stall sampler: a present happened (crash_diag.cpp)
uint32_t import_lock_owner(); // hang dump: thread id holding the import lock, 0 = free
bool fence_value_promised(void* fence, uint64_t value, uint64_t* gpu, uint64_t* now);
void rdna_trace_dump(const void* presented);
void srv_census_dump(); // diagnostic: texture SRVs by outcome / format / dimension / layout // diagnostic: re-read the inputs of the last recorded RDNA draws
void resource_watch_protect(void* page); // D3D12XS_RESOURCE_WATCH: diagnostics only
bool arena_alloc(struct Recording* recording, uint64_t bytes, uint8_t** host, uint64_t* va);
// Reads mip 0 / layer 0 of the resource's image back (waits for the queue to go idle) and
// writes it as a binary PPM through dump_blob(kind, ...). False when it cannot (logged).
bool resource_dump_ppm(const void* resource, const char* kind);
const char* create_stage(uint32_t* thread); // diagnostic: placed-resource creation step, or null
const char* present_stage(); // diagnostic: the step present() is blocked in, or null
HRESULT create_placed_resource_at(uint64_t address, const ResourceDesc* desc,
                                  uint32_t initial_state, const void* clear_value, const void* riid,
                                  void** out);
// Console slot 74 (resource.cpp): registers title memory (`pages` 64 KiB pages at `address`,
// mapped by xmem) with the device; writes a pool index to *out (as uint32_t).
HRESULT register_memory_pool(uint64_t address, uint32_t pages, void* out, void* caller);
// Console slot 127 (resource.cpp): a committed resource. The layer allocates its memory.
HRESULT create_committed_resource(const uint32_t* heap_properties, uint32_t heap_flags,
                                  const ResourceDesc* desc, uint32_t initial_state,
                                  const void* clear_value, const void* protected_session,
                                  uint32_t castable_count, const void* castable_formats,
                                  const void* riid, void** out, void* caller);

// ID3D12DescriptorHeap (descriptor_heap.cpp). `increment` is the device's increment for the
// heap type.
void heap_setup();
HRESULT create_descriptor_heap(const void* desc, uint32_t increment, const void* riid, void** out);

// Canonical metadata of one heap slot (ADR-0001, representation 2): what the API call that wrote
// the slot described. The source of truth for building host descriptors; the guest bytes in
// the heap memory are representation 1.
enum class DescriptorKind : uint8_t {
    empty = 0,    // never written through the API
    null_srv = 1, // CreateShaderResourceView(resource = null, desc)
    null_uav = 2, // CreateUnorderedAccessView(resource = null, counter = null, desc)
    srv_at_address = 3, // console slot 70: SRV of memory described by a resource desc
    srv_buffer = 4,     // CreateShaderResourceView(buffer resource, BUFFER desc)
    uav_buffer = 5,     // CreateUnorderedAccessView(buffer resource, no counter, BUFFER desc)
    srv_texture = 6,    // CreateShaderResourceView(texture resource, texture desc)
    uav_texture = 7,    // CreateUnorderedAccessView(texture resource, no counter, texture desc)
    null_rtv = 8,       // CreateRenderTargetView(resource = null, desc)
    rtv = 9,            // CreateRenderTargetView(resource, desc)
    null_dsv = 10,      // CreateDepthStencilView(resource = null, desc)
    dsv = 11,           // CreateDepthStencilView(resource, desc)
    sampler_x = 12,     // console slot 61: sampler from a console sampler desc (raw bytes kept)
    uav_at_address = 13, // console slot 71: UAV of memory described by a resource desc
};
struct CanonicalDescriptor {
    DescriptorKind kind;
    uint8_t reserved[3];
    uint32_t extra;           // slot 70: the u32 at +0x3c of its view struct (meaning unknown)
    const void* resource;     // not referenced: D3D12 views hold no reference to their resource
    uint64_t address;         // the GPU virtual address of the resource (slot 70: of the view)
    uint8_t view_desc[48];    // the view desc as the title passed it (SRV/UAV desc: 40 bytes)
    uint8_t resource_desc[56]; // the D3D12_RESOURCE_DESC of the resource (slot 70: as passed)
};
static_assert(sizeof(CanonicalDescriptor) == 128);

// What a depth-stencil view selects of its resource's image (views.cpp, from the
// D3D12_DEPTH_STENCIL_VIEW_DESC it was created with): one mip, `layers` array slices from
// `first_layer`, the image's depth-stencil aspects, and the view's D3D12_DSV_FLAGS (1 read-only
// depth, 2 read-only stencil). Null (the reason) when the view does not fit the image: a format of
// another depth family, 1D views, a mip or slice range outside the image.
struct DsvTarget {
    uint32_t mip, first_layer, layers;
    VkImageAspectFlags aspects;
    uint32_t flags;
};
const char* dsv_target(const CanonicalDescriptor& dsv, const ImageRef& image, DsvTarget* out);

// The heap slot a CPU descriptor handle names.
struct HeapSlot {
    uint8_t* guest;                 // the slot's bytes in the heap memory (`increment` of them)
    CanonicalDescriptor* canonical; // its canonical entry
    uint32_t index;
    uint32_t heap_type;
    uint32_t increment;
};
// False when the handle is in no live heap or not on a slot boundary.
bool heap_locate(uint64_t cpu_handle, HeapSlot* out);
bool heap_snapshot(const void* heap, uint64_t handle, CanonicalDescriptor* out);
bool bind_compute_tables(CommandList* list);
// Type (D3D12_DESCRIPTOR_HEAP_TYPE), count and flags of one of our descriptor heaps; false for
// anything else (descriptor_heap.cpp).
bool heap_info(const void* heap, uint32_t* type, uint32_t* count, uint32_t* flags);
// One aligned dword inside a live descriptor heap's memory; false outside every heap.
bool heap_read(uint64_t address, uint32_t* out);
// GPU (= CPU) address of one of our descriptor heaps' memory; 0 for anything else.
uint64_t heap_base(const void* heap);

// View creation (views.cpp). `caller` is the title's return address, for diagnostics.
void create_shader_resource_view(const void* resource, const void* desc, uint64_t dest,
                                 void* caller);
void create_unordered_access_view(const void* resource, const void* counter, const void* desc,
                                  uint64_t dest, void* caller);
// The memory size this layer reserves for a resource (allocation.cpp: the estimate
// GetResourceAllocationInfo reports); 0 for an invalid desc or an unknown format.
uint64_t resource_bound_bytes(const ResourceDesc& desc);
// ID3D12Object::SetName (slot 6 of every D3D12 object, d3d12_xs.cpp): logs the first names
// and returns S_OK. The name is not stored, so GetPrivateData(WKPDID_D3DDebugObjectNameW) does
// not return it (slot 3 stays a diagnostic stub).
HRESULT object_set_name(Object* self, const wchar_t* name);

// Console slot 62 (pipeline.cpp): compute pipeline from a D3D12_COMPUTE_PIPELINE_STATE_DESC.
// Records the desc and a copy of the bytecode; shader translation is not implemented.
HRESULT create_compute_pipeline_x(const void* desc, uint64_t arg2, uint64_t arg3,
                                  const void* riid, void** out, void* caller);

// CreateQueryHeap (query.cpp): desc = D3D12_QUERY_HEAP_DESC {Type, Count, NodeMask}.
HRESULT create_query_heap(const uint32_t* desc, const void* riid, void** out, void* caller);
// True (with the heap's D3D12_QUERY_HEAP_TYPE and count) for a query heap of ours.
bool query_heap_info(const void* heap, uint32_t* type, uint32_t* count);

// CreateCommandSignature (command_signature.cpp).
HRESULT create_command_signature(const void* desc, const void* root_signature, const void* riid,
                                 void** out, void* caller);
// A signature of ours: its stride, argument count and first argument's type
// (D3D12_INDIRECT_ARGUMENT_TYPE: 0 draw, 1 draw indexed, 2 dispatch, 10 dispatch mesh; console
// types above 100); false for anything else.
bool command_signature_info(const void* signature, uint32_t* byte_stride, uint32_t* num_arguments,
                            uint32_t* first_type);

// Console slot 55 (pipeline.cpp): final graphics pipeline from an ISA graphics pipeline plus a
// state block (recorded; not executable).
HRESULT create_final_pipeline(const void* base, uint64_t count, const void* state, const void* riid,
                              void** out, void* caller);

// SetPipelineState hook (pipeline.cpp): translates a bound final graphics pipeline's stages.
void graphics_pipeline_bound(const void* pso, void* caller);

// Console slot 86 (pipeline.cpp): pipeline from a D3D12_PIPELINE_STATE_STREAM_DESC.
HRESULT create_pipeline_from_stream(const void* desc, const void* riid, void** out, void* caller);

// The Vulkan layout of a root signature (rootsig.cpp), the layout dxil-spirv expects: root
// descriptors (CBV/SRV/UAV) are 64-bit device addresses at the start of the push constant block,
// in parameter order; root constants follow, word by word. Descriptor tables are not supported
// yet (supported = false, `why` says it). Parameter types are the RTS0 ones (1 constants, 2 CBV,
// 3 SRV, 4 UAV, 0 table).
struct RootParam {
    uint32_t type;
    uint32_t space, reg;
    uint32_t index;       // root descriptor index, or root-constant word offset
    uint32_t words;       // constants only
    uint32_t push_offset; // byte offset in the push constant block
    uint32_t table_kind, table_offset; // ABI 3 table SRV=5, UAV=6; descriptor offset
};
constexpr uint32_t kMaxRootParams = 64;
struct RootLayout {
    bool supported;
    const char* why;
    uint32_t param_count;
    RootParam params[kMaxRootParams];
    uint32_t descriptors, constant_words, push_bytes;
    VkPipelineLayout layout;
    VkDescriptorSetLayout table_layout;
    uint32_t table_count;
};
// The layout of one of our root signature objects; null for anything else.
const RootLayout* root_signature_layout(const void* root_signature);

// The imported VkBuffer and offset holding [va, va + bytes) (importing the live buffer resource
// that contains it on demand); false when no import covers the range (resource.cpp). The buffer
// stays alive through a retained recording when ownership is supplied.
bool va_to_buffer(uint64_t va, uint64_t bytes, VkBuffer* buffer, uint64_t* offset,
                  struct Recording* ownership = nullptr);

// The compute VkPipeline (null when it cannot run) and root layout of one of our compute
// pipeline objects; false for anything else (pipeline.cpp).
bool compute_pipeline_info(const void* pso, VkPipeline* pipeline, const RootLayout** root);
uint64_t isa_pipeline_code_hash(const void* pso, uint32_t k); // diagnostics; 0: not ISA
// Helios (compute): an ISA compute pipeline (slot 67) made runnable at Dispatch
// (D3D12XS_RDNA_COMPUTE=1, commandlist.cpp). One entry of the table the stage reads through its
// table-pointer user SGPR, from its metadata blob (pipeline.cpp parse_table_records): kind 0x300
// SRV, 0x302 CBV, 0x303 UAV; dword offset in the table; descriptor dwords (8 T#, 4 V#); the root
// parameter whose descriptor table it is in, and the user SGPR that receives that table's address.
struct IsaTableRecord {
    uint32_t kind, offset, dwords, param, sgpr;
};
constexpr uint32_t kIsaMaxTableRecords = 32;
constexpr uint32_t kIsaComputePushBytes = 128; // user SGPRs s0..s31, push words 0..31
struct IsaCompute {
    VkPipeline pipeline;
    VkPipelineLayout layout; // push constants only (kIsaComputePushBytes)
    uint32_t user_sgprs;      // RSRC2.USER_SGPR
    uint32_t user_sgpr_reads; // s0..s31 the program reads before writing them
    uint64_t code_hash;
    uint32_t record_count;
    IsaTableRecord records[kIsaMaxTableRecords];
};
// Translates the stage and builds its VkPipeline on first use (kept in the pipeline). False with
// `refusal` (a string literal) and the translator's `message` when the stage cannot run.
bool isa_compute_prepare(const void* pso, IsaCompute* out, const char** refusal, char* message,
                         uint32_t message_bytes);

// Console device slots 67 (compute) and 57 (graphics) (pipeline.cpp).
HRESULT create_isa_pipeline(const void* desc, const void* riid, void** out, void* caller,
                            bool graphics);

// Writes `bytes` at `data` to D3D12XS_SHADER_DUMP as <kind>-<fnv1a64>.bin when that variable is
// set (derived from the title: outside the repository); returns the hash (pipeline.cpp).
uint64_t dump_blob(const char* kind, const void* data, uint64_t bytes);
// Copies guest memory when [va, va + bytes) is committed and readable (rdna_draw.cpp).
bool read_guest_memory(uint64_t va, void* out, uint64_t bytes);

// Root signatures (rootsig.cpp).
HRESULT serialize_versioned_root_signature(const void* desc, void** blob, void** error,
                                           void* caller);
HRESULT create_root_signature(uint32_t node_mask, const void* blob, uint64_t size,
                              const void* riid, void** out, void* caller);

// GetResourceAllocationInfo (allocation.cpp): writes D3D12_RESOURCE_ALLOCATION_INFO to `ret`.
void* get_resource_allocation_info(void* ret, uint32_t visible_mask, uint32_t count,
                                   const ResourceDesc* descs, void* caller, void* infos1 = nullptr);

void create_render_target_view(const void* resource, const void* desc, uint64_t dest,
                               void* caller);
void create_depth_stencil_view(const void* resource, const void* desc, uint64_t dest,
                               void* caller);
// Console slot 61 (views.cpp): sampler from the console sampler desc (layout not decoded).
void create_sampler_x(const void* desc, uint64_t dest, void* caller);
// CopyDescriptorsSimple (views.cpp): guest bytes and canonical entries of `count` slots.
void copy_descriptors_simple(uint32_t count, uint64_t dest, uint64_t src, uint32_t heap_type,
                             void* caller);
// Console slot 70: (resource desc, view struct {SRV desc, u64 GPU address @+0x28, u32 @+0x3c},
// dest).
void create_srv_at_address(const ResourceDesc* resource_desc, const void* view, uint64_t dest,
                           void* caller);
void create_uav_at_address(const ResourceDesc* resource_desc, const void* view, uint64_t dest,
                           void* caller);

// Command queue submission (queue.cpp).
void queue_setup(void** queue_vtable);

// The timeline semaphore of a fence object (null for anything else).
VkSemaphore fence_semaphore(void* fence);
void fence_track_submission(void* fence, uint64_t value, uint64_t serial);

// ID3D12Fence over a Vulkan timeline semaphore (fence.cpp).
void fence_setup();
HRESULT create_fence(uint64_t initial_value, uint32_t flags, const void* riid, void** out);

} // namespace d3d
