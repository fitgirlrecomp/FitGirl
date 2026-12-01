// Console graphics command list over a Vulkan command buffer (layout: objects.hpp).
//
// Slots implemented (public ID3D12GraphicsCommandList order where the title's calls confirm it):
//    1/2 AddRef/Release
//    7   GetDevice(riid, void**)
//    8   GetType() -> D3D12_COMMAND_LIST_TYPE
//    9   Close()            vkEndCommandBuffer (the title calls it right after creation)
//   10   Reset(allocator, pso)  takes a command buffer from the allocator (allocator.cpp keeps
//          them for reuse after its own Reset) and begins it; an initial pso stops (not yet)
//   15   CopyBufferRegion(dst, dstOffset, src, srcOffset, bytes)   slot ASSUMED from the public
//          order (the title has not called it yet); vkCmdCopyBuffer between the resources'
//          imported title memory
//  131/132 console pipeline syncs (0x418/0x420), arguments (u64, u64, u64, mask on the stack),
//          e.g. (0x700000, 0, 0, 0xffffffffff00) and (0xc3c0, 0x80020000, 0, 0xffffffffff00).
//          Hypothesis: cache flush / wait operations. Recorded as a full memory barrier
//          (all commands -> all commands), which over-synchronizes but cannot under-synchronize.
// Other slots are diagnostic. Inline packet writes never happen: the console area is zero
// (see objects.hpp), so the title calls methods such as slot 14 (Dispatch) instead.
#include <rt/rdna_draw_rules.hpp>
#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "objects.hpp"
#include "recording.hpp"
#include "stats.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
}

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

// The interfaces the list answers, as the title asks for them: the console graphics command
// list and the public ID3D12GraphicsCommandList (its vtable is a prefix of the console one).
constexpr rt::Guid kListIid = rt::guid("c3827890-4024-474c-98cf-645b51dc4874");
constexpr rt::Guid kGraphicsListIid = rt::guid("5b160d0f-ac1b-4185-8ba8-b3ae42a5a455");
constexpr rt::Guid kCommandListIid = rt::guid("7116d91c-e7e4-47ce-b8c6-ec8168f437e5");

bool known_list_iid(const void* riid) {
    return riid != nullptr && (rt::same(riid, kListIid) || rt::same(riid, kGraphicsListIid) ||
                               rt::same(riid, kCommandListIid) || rt::same(riid, rt::kIUnknown));
}
constexpr HRESULT kFail = static_cast<HRESULT>(0x80004005);
constexpr rt::DWORD kHeapZeroMemory = 0x8;

constinit void* g_vt_list[kSlots] = {};

uint32_t list_add_ref(CommandList* l) {
    return __atomic_add_fetch(&l->refs, 1, __ATOMIC_RELAXED);
}

uint32_t list_release(CommandList* l) {
    const uint32_t left = __atomic_sub_fetch(&l->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        // The command buffer belongs to the allocator's pool and goes with it; a list released
        // while its work is in flight must not free it here.
        if (l->recording)
            --l->allocator->recording_count;
        graphics_destroy(l);
        rdna_destroy(l);
        recording_release(l->ownership);
        HeapFree(GetProcessHeap(), 0, l);
    }
    return left;
}

// The generic QueryInterface reads the object header at offset 8, which here is the console
// area: the list answers its own interface ids.
HRESULT list_query_interface(CommandList* l, const void* riid, void** out) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    const bool known = known_list_iid(riid);
    Line()
        .str("d3d12_xs.dll: command list QueryInterface iid=")
        .guid(riid)
        .str(known ? " -> self" : " -> E_NOINTERFACE")
        .emit();
    if (!known)
        return kNoInterface;
    list_add_ref(l);
    *out = l;
    return kOk;
}

HRESULT list_get_device(CommandList*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

uint32_t list_get_type(CommandList* l) {
    return l->type;
}

HRESULT list_close(CommandList* l) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 9, "Close", &calls, __builtin_return_address(0));
    if (!l->recording) {
        Line()
            .str("d3d12_xs.dll: Close on a closed list")
            .kv("list", reinterpret_cast<uint64_t>(l))
            .emit();
        return kFail;
    }
    graphics_close(l);
    const auto& b = vkb::get();
    stats::add(stats::kListsClosed);
    // Make the list's writes visible to the host once the queue's fence signals: the title
    // reads results through its own (imported) memory. Conservative, like the syncs.
    VkMemoryBarrier2 mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    b.cmd_pipeline_barrier2(l->cb, &dep);
    stats::add(stats::kFullBarriers);
    const VkResult r = b.end_command_buffer(l->cb);
    l->recording = false;
    --l->allocator->recording_count;
    if (r != VK_SUCCESS || !l->ownership->valid) {
        Line()
            .str("d3d12_xs.dll: vkEndCommandBuffer")
            .kv("VkResult", static_cast<uint32_t>(r))
            .emit();
        return kFail;
    }
    return kOk;
}

void full_barrier(CommandList* l) {
    if (graphics_active(l)) { l->ownership->valid = false; return; }
#ifndef D3D_FAULT_BARRIER_ON_CLOSED_LIST
    if (!l->recording)
        return;
#endif
    // (The fault build, a negative control for the validation-layer test only, records into a
    // closed command buffer: the layer must report it.)
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    stats::add(stats::kFullBarriers);
    vkb::get().cmd_pipeline_barrier(l->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0,
                                    nullptr);
}

void list_sync_131(CommandList* l, uint64_t a, uint64_t b, uint64_t c, uint64_t mask) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 131, "console sync (0x418) -> full barrier", &calls,
             __builtin_return_address(0), a, b, mask);
    (void)c;
    stats::add(stats::kConsoleSyncs);
    full_barrier(l);
}

void list_sync_132(CommandList* l, uint64_t a, uint64_t b, uint64_t c, uint64_t mask) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 132, "console sync (0x420) -> full barrier", &calls,
             __builtin_return_address(0), a, b, mask);
    (void)c;
    stats::add(stats::kConsoleSyncs);
    full_barrier(l);
}

bool begin(CommandList* l) {
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (vkb::get().begin_command_buffer(l->cb, &bi) != VK_SUCCESS) {
        l->ownership->valid = false;
        return false;
    }
    l->recording = true;
    ++l->allocator->recording_count;
    return true;
}

void reset_compute_state(CommandList* l);
void list_set_pipeline_state(CommandList* l, const void* pso);

HRESULT list_reset(CommandList* l, CommandAllocator* allocator, void* pso) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 10, "Reset", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(allocator), reinterpret_cast<uint64_t>(pso));
    if (allocator == nullptr || allocator->recording_count)
        return kInvalidArg;
    if (l->recording) {
        Line()
            .str("d3d12_xs.dll: Reset on a list still recording")
            .kv("list", reinterpret_cast<uint64_t>(l))
            .emit();
        return kFail;
    }
    if (pso && !graphics_pipeline_known(pso) && !is_final_graphics_pipeline(pso)) {
        VkPipeline pipeline{}; const RootLayout* root=nullptr;
        if(!compute_pipeline_info(pso,&pipeline,&root)) return kInvalidArg;
    }
    const VkCommandBuffer cb = allocator_take(allocator);
    if (cb == VK_NULL_HANDLE)
        return kOutOfMemory;
    Recording* ownership = recording_create(allocator);
    if (!ownership)
        return kOutOfMemory;
    recording_release(l->ownership);
    l->ownership = ownership;
    l->allocator = allocator;
    l->cb = cb;
    graphics_reset(l);
    rdna_reset(l);
    reset_compute_state(l);
    if (!begin(l)) return kFail;
    if (pso != nullptr) // initial pipeline state (D3D12): as SetPipelineState
        list_set_pipeline_state(l, pso);
    return kOk;
}

// Console list slot 32: SetDescriptorHeaps(count, heaps) (public slot 28; the title,
// exe+0x144e4cac2, passes 2 and an array of its CBV/SRV/UAV and sampler heaps). Keeps the bound
// shader-visible heaps for descriptor tables. Refused (logged, nothing bound) for anything that is
// not one of our shader-visible heaps, two heaps of one type, or more than two heaps (D3D12 rules).
void list_set_descriptor_heaps(CommandList* l, uint32_t count, void* const* heaps) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 32, "SetDescriptorHeaps", &calls, __builtin_return_address(0), count,
             reinterpret_cast<uint64_t>(heaps));
    const void* bound[2] = {nullptr, nullptr};
    const char* bad = count > 2 || (count != 0 && heaps == nullptr) ? "count" : nullptr;
    for (uint32_t i = 0; bad == nullptr && i < count; ++i) {
        uint32_t type = 0, n = 0, flags = 0;
        if (!heap_info(heaps[i], &type, &n, &flags))
            bad = "not one of our descriptor heaps";
        else if (type > 1 || (flags & 1) == 0)
            bad = "not a shader-visible CBV/SRV/UAV or sampler heap";
        else if (bound[type] != nullptr)
            bad = "two heaps of the same type";
        else
            bound[type] = heaps[i];
    }
    if (bad != nullptr) {
        Line().str("d3d12_xs.dll: SetDescriptorHeaps refused: ").str(bad).kv("count", count).emit();
        return;
    }
    if (!recording_hold(l->ownership, bound[0]) || !recording_hold(l->ownership, bound[1]))
        return;
    if (l->compute_root && (bound[0] != l->descriptor_heaps[0] || bound[1] != l->descriptor_heaps[1]))
        for (uint32_t i = 0; i < l->compute_root->param_count; ++i)
            if (l->compute_root->params[i].type == 0)
                l->root_valid &= ~(uint64_t{1} << i);
    l->descriptor_heaps[0] = bound[0];
    l->descriptor_heaps[1] = bound[1];
}

// Console list slot 71 (address, value, a, b), return ignored (exe+0x144ed46a3). The title
// passes base + frame * 72 + index * 4 of its own per-frame u32 array and a 32-bit value: a GPU
// write of `value` to `address` when the list reaches that point (markers / breadcrumbs),
// ASSUMED from that shape; a and b were 0 (logged when not). Recorded as a 4-byte
// vkCmdFillBuffer on the import that holds the address, between full barriers; when no import
// holds it, nothing is written (logged: the title would read a stale value).
// a and b are 32-bit: their low halves were always 0 and only the upper halves of the registers
// varied (0x22, 0x26, 0x0d, 0x0e << 32: leftovers, boot s15). The address is title memory that no
// resource import may hold yet: its page is imported on demand (held by the recording), so the
// marker is written; before, every such write was dropped.
void list_write_value(CommandList* l, uint64_t address, uint32_t value, uint32_t a, uint32_t b) {
    if (graphics_active(l)) { l->ownership->valid = false; return; }
    static constinit uint64_t calls = 0, missed = 0;
    log_call(&l->meta, 71, "write 32-bit value (address, value) -> vkCmdFillBuffer", &calls,
             __builtin_return_address(0), address, value, a);
    if (a != 0 || b != 0)
        Line()
            .str("d3d12_xs.dll: list slot 71: unknown arguments not zero")
            .kv("a", a)
            .kv("b", b)
            .emit();
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0;
    if (l->recording && (address & 3) == 0 && !va_to_buffer(address, 4, &buffer, &offset, l->ownership))
        va_import_guest(address, 4, l->ownership); // then the lookup below can find it
    if (!l->recording || (address & 3) != 0 || !va_to_buffer(address, 4, &buffer, &offset, l->ownership)) {
        if (rt::should_log(rt::bump(&missed), 16))
            Line()
                .str("d3d12_xs.dll: list slot 71: value NOT written (closed list, unaligned, or no "
                     "import holds it)")
                .kv("address", address)
                .kv("value", value)
                .emit();
        return;
    }
    full_barrier(l);
    vkb::get().cmd_fill_buffer(l->cb, buffer, offset, 4, value);
    full_barrier(l);
}

// Console list slot 62 (destination VA, source VA, bytes, flags), return ignored: a GPU copy of
// `bytes` bytes between two guest addresses, destination first (not the public order's EndEvent,
// which takes no arguments). The one call site, exe+0x140979699, reads a buffer back to the CPU:
// exe+0x140979750 wraps an existing buffer object (+0x30); exe+0x1409799e0, when the buffer's
// memory is not CPU-visible (exe+0x144f668f0), allocates a CPU block of its size (exe+0x144f97130)
// as the object's +0x50 and CPU address (+0x18), writes nothing into it, and the caller then
// records slot 62(list, +0x50, the buffer's GPU address (+0x30 through GetGPUVirtualAddress),
// size (+0x24, 32-bit), flags 0 (32-bit)) and flushes the list (exe+0x1409796d0) before using
// the block. Boot vulkan-rai12 slot62dir: the fresh block held heap garbage, the GPU buffer
// (a GPU-only page mapping) structured data. 49dd195 had the order reversed (an upload).
// Recorded as vkCmdCopyBuffer between full barriers (ordered against the list's other work; Close
// makes it visible to the host once the fence signals); title memory no import holds yet is
// imported on demand (slot 71), a GPU-only page mapping through its pool alias. NOT copied,
// logged: flags other than 0 (not examined), overlapping ranges, either range not importable.
void list_copy_bytes(CommandList* l, uint64_t destination, uint64_t source, uint32_t bytes,
                     uint32_t flags) {
    if (graphics_active(l)) { l->ownership->valid = false; return; }
    static constinit uint64_t calls = 0, missed = 0;
    log_call(&l->meta, 62, "copy bytes (destination VA, source VA, bytes, flags) -> vkCmdCopyBuffer",
             &calls, __builtin_return_address(0), destination, source, bytes);
    if (bytes == 0)
        return;
    VkBuffer src_buffer = VK_NULL_HANDLE, dst_buffer = VK_NULL_HANDLE;
    uint64_t src_offset = 0, dst_offset = 0;
    const char* missing = nullptr;
    if (!l->recording)
        missing = "closed list";
    else if (flags != 0)
        missing = "flags not examined";
    else if (source > UINT64_MAX - bytes || destination > UINT64_MAX - bytes)
        missing = "range wraps";
    else if (source < destination + bytes && destination < source + bytes)
        missing = "ranges overlap";
    else {
        if (!va_to_buffer(source, bytes, &src_buffer, &src_offset, l->ownership))
            va_import_guest(source, bytes, l->ownership);
        if (!va_to_buffer(destination, bytes, &dst_buffer, &dst_offset, l->ownership))
            va_import_guest(destination, bytes, l->ownership);
        if (!va_to_buffer(source, bytes, &src_buffer, &src_offset, l->ownership))
            missing = "source not importable";
        else if (!va_to_buffer(destination, bytes, &dst_buffer, &dst_offset, l->ownership))
            missing = "destination not importable";
    }
    if (missing != nullptr) {
        if (rt::should_log(rt::bump(&missed), 16))
            Line()
                .str("d3d12_xs.dll: list slot 62: bytes NOT copied: ")
                .str(missing)
                .kv("destination", destination)
                .kv("source", source)
                .kv("bytes", bytes)
                .kv("flags", flags)
                .kv("missed", missed)
                .emit();
        return;
    }
    full_barrier(l);
    const VkBufferCopy region{src_offset, dst_offset, bytes};
    vkb::get().cmd_copy_buffer(l->cb, src_buffer, dst_buffer, 1, &region);
    full_barrier(l);
}

// Console list slot 72 (address, a, b, c): the title passes base + index * 8 of its own array, 0,
// 0, 1 (exe+0x142482b31): ASSUMED a 64-bit GPU timestamp write to `address` (slot 71's shape,
// 8-byte entries). NOT IMPLEMENTED: nothing is written and every call is logged (the title reads
// stale values); it needs a query pool and the on-demand import of the title's memory.
void list_write_timestamp(CommandList* l, uint64_t address, uint64_t a, uint64_t b, uint32_t c) {
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 16))
        Line().str("d3d12_xs.dll: list slot 72 (timestamp write?) NOT implemented: nothing written")
            .kv("list", reinterpret_cast<uint64_t>(l)).kv("address", address).kv("a", a).kv("b", b).kv("c", c)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0))).emit();
}

// Console list slot 52 = ClearRenderTargetView(rtv handle, float color[4], rect count, rects):
// the console list is the public one shifted by four after slot 28 (see the slot table below),
// and public 48 is ClearRenderTargetView. The title's first call passes a CPU descriptor
// handle in an RTV heap, a color pointer and 0 rects (checked against the shape; the slot
// itself follows from the shift). Clears every mip and layer of the view's resource image with
// vkCmdClearColorImage. NOT implemented, and refused loudly: rects, views of a null resource,
// resources without an image, and views that select a sub-range (the view desc is not applied).
void list_clear_rtv(CommandList* l, uint64_t handle, const float* color, uint32_t rect_count,
                    const void* rects) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 52, "ClearRenderTargetView -> vkCmdClearColorImage", &calls,
             __builtin_return_address(0), handle, reinterpret_cast<uint64_t>(color), rect_count);
    void* caller = __builtin_return_address(0);
    HeapSlot slot{};
    if (!heap_locate(handle, &slot) || slot.canonical == nullptr ||
        slot.canonical->kind != DescriptorKind::rtv || color == nullptr || rect_count != 0 ||
        rects != nullptr) {
        rt::stub("d3d12_xs.dll", "console-command-list::ClearRenderTargetView(unsupported form)",
                 caller, handle, reinterpret_cast<uint64_t>(color), rect_count,
                 slot.canonical != nullptr ? static_cast<uint64_t>(slot.canonical->kind) : 99);
    }
    ImageRef img{};
    if (!resource_image(slot.canonical->resource, &img))
        rt::stub("d3d12_xs.dll", "console-command-list::ClearRenderTargetView(no image backing)",
                 caller, handle, reinterpret_cast<uint64_t>(slot.canonical->resource), 0, 0);
    if (!l->recording)
        return;
    VkClearColorValue value{};
    const uint32_t kind = rt::clear_value_kind(static_cast<uint32_t>(img.format));
    for (unsigned i = 0; i < 4; ++i) {
        if (kind == 1)
            value.uint32[i] = color[i] <= 0.0f ? 0u : color[i] >= 4294967040.0f ? 0xffffffffu : static_cast<uint32_t>(color[i]);
        else if (kind == 2)
            value.int32[i] = color[i] <= -2147483648.0f ? INT32_MIN : color[i] >= 2147483520.0f ? INT32_MAX : static_cast<int32_t>(color[i]);
        else
            value.float32[i] = color[i];
    }
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0,
                                  VK_REMAINING_ARRAY_LAYERS};
    full_barrier(l);
    vkb::get().cmd_clear_color_image(l->cb, img.image, VK_IMAGE_LAYOUT_GENERAL, &value, 1,
                                     &range);
    full_barrier(l);
    stats::add(stats::kClears);
}

// Console list slot 51 = ClearDepthStencilView(dsv handle, flags, depth, stencil, rect count,
// rects): public 47 + 4, the shift of every list slot from public 28 on. The title's first call
// (boot t15, caller exe+0x1450a64b3) passes flags 2 (stencil only), no rects, on a 256x256
// R32G8X24_TYPELESS resource. D3D12_CLEAR_FLAG_DEPTH 1 / STENCIL 2 pick the aspects, which are
// cleared with vkCmdClearDepthStencilImage on the view's mip and slices (dsv_target). An aspect
// the format lacks (stencil of D32 or D16) is skipped and logged. Refused loudly: other flag
// bits, rects, a view without an image or that does not fit it.
void list_clear_dsv(CommandList* l, uint64_t handle, uint32_t flags, float depth, uint32_t stencil,
                    uint32_t rect_count, const void* rects) {
    static constinit uint64_t calls = 0, no_aspect = 0;
    log_call(&l->meta, 51, "ClearDepthStencilView", &calls, __builtin_return_address(0), handle, flags,
             rect_count);
    void* caller = __builtin_return_address(0);
    HeapSlot slot{};
    ImageRef img{};
    DsvTarget view{};
    if (!heap_locate(handle, &slot) || slot.canonical == nullptr ||
        slot.canonical->kind != DescriptorKind::dsv || flags == 0 || (flags & ~3u) != 0 ||
        rect_count != 0 || rects != nullptr || !resource_image(slot.canonical->resource, &img))
        rt::stub("d3d12_xs.dll", "console-command-list::ClearDepthStencilView(unsupported form)",
                 caller, handle, flags, rect_count, 0);
    if (const char* why = dsv_target(*slot.canonical, img, &view); why != nullptr) {
        Line().str("d3d12_xs.dll: ClearDepthStencilView: ").str(why)
            .kv("vk_format", static_cast<uint32_t>(img.format)).kv("mips", img.mips).kv("layers", img.layers).emit();
        rt::stub("d3d12_xs.dll", "console-command-list::ClearDepthStencilView(view does not fit the image)",
                 caller, handle, flags, rect_count, 0);
    }
    const VkImageAspectFlags aspects =
        ((flags & 1) != 0 ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) |
        ((flags & 2) != 0 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
    if ((aspects & ~view.aspects) != 0 && rt::should_log(rt::bump(&no_aspect), 8))
        Line().str("d3d12_xs.dll: ClearDepthStencilView: stencil clear of a format without stencil, skipped")
            .kv("flags", flags).kv("vk_format", static_cast<uint32_t>(img.format)).emit();
    if (!l->recording || (aspects & view.aspects) == 0)
        return;
    recording_hold(l->ownership, slot.canonical->resource);
    // Depth outside [0, 1] is not clearable without VK_EXT_depth_range_unrestricted (nor valid in
    // D3D12): clamped.
    const float d = depth >= 0.0f ? (depth <= 1.0f ? depth : 1.0f) : 0.0f;
    const VkClearDepthStencilValue value{d, stencil & 0xff};
    const VkImageSubresourceRange range{aspects & view.aspects, view.mip, 1, view.first_layer, view.layers};
    full_barrier(l);
    vkb::get().cmd_clear_depth_image(l->cb, img.image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
    full_barrier(l);
}

// Console list slot 74 (address, mode, value, flag), return ignored (exe+0x142484b0c and
// exe+0x14248ff7c, two title wrappers that differ only in the stack flag). The title's wrapper at
// exe+0x14031a6f0 passes the address held in 0x1475e75d0 (an 8-byte, 8-aligned allocation) and the
// 64-bit value in 0x146891a00; the title's CPU path for the same thing (exe+0x14044b6b0) stores
// that 64-bit value to that address. So: a GPU write of a 64-bit value when the list reaches it
// (mode 7 the only one seen; the flag 0/1 is logged, its meaning unknown). Recorded as an 8-byte
// write (two 4-byte vkCmdFillBuffer, low then high) between full barriers on the title memory, its page imported on demand (held
// by the recording), as slot 71. Other modes stay unresolved (counted and logged).
void list_write_value64(CommandList* l, uint64_t address, uint32_t mode, uint64_t value, uint32_t flag) {
    static constinit uint64_t calls = 0, missed = 0;
    log_call(&l->meta, 74, "write 64-bit value (address, mode 7, value)", &calls,
             __builtin_return_address(0), address, mode, value);
    if (mode != 7) {
        stats::add(stats::kUnresolvedListOps);
        Line().str("d3d12_xs.dll: list slot 74 mode not examined: nothing written").kv("mode", mode)
            .kv("address", address).kv("value", value).kv("flag", flag).emit();
        return;
    }
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0;
    if (l->recording && (address & 7) == 0 && !va_to_buffer(address, 8, &buffer, &offset, l->ownership))
        va_import_guest(address, 8, l->ownership);
    if (!l->recording || (address & 7) != 0 || !va_to_buffer(address, 8, &buffer, &offset, l->ownership)) {
        if (rt::should_log(rt::bump(&missed), 16))
            Line().str("d3d12_xs.dll: list slot 74: value NOT written (closed list, unaligned, or not importable)")
                .kv("address", address).kv("value", value).emit();
        return;
    }
    full_barrier(l);
    vkb::get().cmd_fill_buffer(l->cb, buffer, offset, 4, static_cast<uint32_t>(value));
    vkb::get().cmd_fill_buffer(l->cb, buffer, offset + 4, 4, static_cast<uint32_t>(value >> 32));
    full_barrier(l);
}

// Console list slot 146 Barrier(groupCount, groups) = ID3D12GraphicsCommandList7::Barrier
// (enhanced barriers). VERIFIED by structure, not by name: a probe of the first call showed
// group {type 1, count 1, pointer} (D3D12_BARRIER_GROUP, type TEXTURE) and the pointed entry
// {SyncBefore 0x1000 (ALL_SHADING), SyncAfter 0x40 (RENDER_TARGET), AccessBefore 0x10 (UAV),
// AccessAfter 8 (RENDER_TARGET), LayoutBefore 3 (UAV), LayoutAfter 2 (RENDER_TARGET),
// pResource 0x2783db0, Subresources.IndexOrFirstMipLevel 0xffffffff} (D3D12_TEXTURE_BARRIER),
// whose every field is a valid enum value of that structure. Recorded as the same full memory
// barrier as ResourceBarrier (ADR-0003: over-synchronizes, never under-synchronizes). LIMITATION:
// image layout transitions are NOT applied, because texture resources have no VkImage backing
// yet; they are counted (stats `texture_layout_transitions`) so that they are not lost silently.
struct BarrierGroup {
    uint32_t type; // 0 GLOBAL, 1 TEXTURE, 2 BUFFER
    uint32_t count;
    const void* barriers;
};
void list_barrier(CommandList* l, uint32_t group_count, const BarrierGroup* groups) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 146, "Barrier (enhanced barriers) -> full barrier", &calls,
             __builtin_return_address(0), group_count, reinterpret_cast<uint64_t>(groups));
    if (groups == nullptr && group_count != 0)
        rt::stub("d3d12_xs.dll", "console-command-list::Barrier(null groups)",
                 __builtin_return_address(0), group_count, 0, 0, reinterpret_cast<uint64_t>(l));
    for (uint32_t i = 0; i < group_count; ++i) {
        if (groups[i].type > 2)
            rt::stub("d3d12_xs.dll", "console-command-list::Barrier(unknown group type)",
                     __builtin_return_address(0), i, groups[i].type, groups[i].count,
                     reinterpret_cast<uint64_t>(l));
        if (groups[i].type == 1)
            stats::add(stats::kTextureLayoutTransitions, groups[i].count);
    }
    full_barrier(l);
}

// Console list slot 139 (allocator, a, b) -> HRESULT, asserted by the title (exe+0x142474cce),
// called on a closed list right after the allocator got its memory callback (allocator slot 9).
// ASSUMED: the console's Reset(allocator, initial pipeline state = a, b unknown); delegates to
// Reset (slot 10) and logs b when it is not zero.
HRESULT list_reset_x(CommandList* l, CommandAllocator* allocator, void* pso, uint64_t b) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 139, "console Reset (allocator, pso, b) -> Reset", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(allocator),
             reinterpret_cast<uint64_t>(pso), b);
    if (b != 0)
        Line()
            .str("d3d12_xs.dll: list slot 139: unknown third argument not zero")
            .kv("b", b)
            .emit();
    return list_reset(l, allocator, pso);
}

void list_copy_buffer_region(CommandList* l, void* dst, uint64_t dst_offset, void* src,
                             uint64_t src_offset, uint64_t bytes) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 15, "CopyBufferRegion", &calls, __builtin_return_address(0), dst_offset,
             src_offset, bytes);
    if (graphics_active(l)) { l->ownership->valid = false; return; }
    VkBuffer vd{}, vs{};
    uint64_t od = 0, os = 0;
    if (!l->recording || !resource_vk_buffer(dst, &vd, &od) || !resource_vk_buffer(src, &vs, &os)) {
        if (l->recording)
            l->ownership->valid = false;
        Line()
            .str("d3d12_xs.dll: CopyBufferRegion not recorded (closed list or unbacked resource)")
            .kv("dst", reinterpret_cast<uint64_t>(dst))
            .kv("src", reinterpret_cast<uint64_t>(src))
            .emit();
        return;
    }
    ResourceDesc src_desc{}, dst_desc{};
    uint64_t address = 0;
    if (!resource_info(src, &address, &src_desc) || !resource_info(dst, &address, &dst_desc) ||
        src_offset > src_desc.width || bytes > src_desc.width - src_offset ||
        dst_offset > dst_desc.width || bytes > dst_desc.width - dst_offset) {
        l->ownership->valid = false;
        Line().str("d3d12_xs.dll: CopyBufferRegion out of resource bounds").emit();
        return;
    }
    if (!bytes)
        return;
    if (vs == vd && os + src_offset < od + dst_offset + bytes &&
        od + dst_offset < os + src_offset + bytes) {
        l->ownership->valid = false;
        Line().str("d3d12_xs.dll: CopyBufferRegion overlaps an aliased allocation").emit();
        return;
    }
    if (!recording_hold(l->ownership, src) || !recording_hold(l->ownership, dst))
        return;
    VkBufferCopy c{os + src_offset, od + dst_offset, bytes};
    vkb::get().cmd_copy_buffer(l->cb, vs, vd, 1, &c);
}

// ---- Compute ---------------------------------------------------------------------------------
//
// Console list slot order, from the package's XboxBvhBuilder.dll (its compute recording; every
// command reaches the vtable because the inline packet path at list+0x18 never has room) and the
// title: public order up to slot 26, then public + 4 from public 28 on, up to the end of the
// public ID3D12GraphicsCommandList (59 -> 63); higher slots are console-specific.
//   14 Dispatch(0x200, 1, 1)                  25 SetPipelineState(pso)
//   26 ResourceBarrier(1, {UAV, null})        32 SetDescriptorHeaps(2, heaps)       (public 28)
//   33 SetComputeRootSignature(rs)  (29)      37 SetComputeRoot32BitConstant(2, 0x4000, 0) (33)
//   39 SetComputeRoot32BitConstants(0, n, data, 0) (35)
//   43 root SRV (index, VA) (39)              45 root UAV (index, VA), 77 calls (41)
//   41 root CBV (37): by the same shift, not yet seen in a call.
//   80 console dispatch (x, 1, 1, flags 0x20 / 0x8020)
// Argument shapes match each public method; the console-only meaning of 80's flags is unknown.

void reset_compute_state(CommandList* l) {
    l->descriptor_heaps[0] = l->descriptor_heaps[1] = nullptr;
    l->compute_root = nullptr;
    l->compute_pso = nullptr;
    l->compute_pipeline = VK_NULL_HANDLE;
    l->root_valid = 0;
    __builtin_memset(l->push, 0, sizeof l->push);
}

// 33 SetComputeRootSignature (public 29): binds the layout; root arguments become undefined (D3D12).
void list_set_compute_root_signature(CommandList* l, const void* rs) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 33, "SetComputeRootSignature", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(rs));
    l->compute_root = root_signature_layout(rs);
    if (l->compute_root)
        recording_hold(l->ownership, rs);
    l->root_valid = 0;
    __builtin_memset(l->push, 0, sizeof l->push);
    if (l->compute_root == nullptr && rs != nullptr)
        Line()
            .str("d3d12_xs.dll: SetComputeRootSignature: not one of our root signatures")
            .kv("rs", reinterpret_cast<uint64_t>(rs))
            .emit();
}

// 25 SetPipelineState.
void list_set_pipeline_state(CommandList* l, const void* pso) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 25, "SetPipelineState", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(pso));
    rdna_pipeline_bound(l, is_final_graphics_pipeline(pso) ? pso : nullptr);
    if (graphics_try_set_pipeline(l,pso)) {
        l->compute_pso=nullptr; l->compute_pipeline=VK_NULL_HANDLE; return;
    }
    VkPipeline p = VK_NULL_HANDLE;
    const RootLayout* root = nullptr;
    graphics_pipeline_bound(pso, __builtin_return_address(0));
    const bool known = compute_pipeline_info(pso, &p, &root);
    l->compute_pso = known ? pso : nullptr;
    l->compute_pipeline = known ? p : VK_NULL_HANDLE;
    l->compute_isa = !known && isa_pipeline_code_hash(pso, 0) != 0 ? pso : nullptr;
    if (known)
        recording_hold(l->ownership, pso);
}

const RootParam* root_param(CommandList* l, uint32_t index, uint32_t want_type, const char* what) {
    const RootLayout* r = l->compute_root;
    const RootParam* p = r != nullptr && index < r->param_count ? &r->params[index] : nullptr;
    if (p == nullptr || (want_type == ~0u ? p->type < 2 : p->type != want_type)) {
        Line()
            .str("d3d12_xs.dll: ")
            .str(what)
            .str(": root parameter does not match the root signature")
            .kv("index", index)
            .kv("type", p != nullptr ? p->type : ~0u)
            .emit();
        return nullptr;
    }
    return p;
}

// Console slot 35 follows the public root-table position plus the observed console shift.
// The synthetic fixture validates this layer's call shape; title compatibility remains partial.
void list_set_compute_root_table(CommandList* l, uint32_t index, uint64_t handle) {
    const RootParam* param = root_param(l, index, 0, "SetComputeRootDescriptorTable");
    if (!param)
        return;
    l->descriptor_tables[index] = handle;
    CanonicalDescriptor ignored{};
    const bool valid = heap_snapshot(l->descriptor_heaps[0], handle, &ignored);
    l->root_valid = valid ? l->root_valid | (uint64_t{1} << index)
                         : l->root_valid & ~(uint64_t{1} << index);
    if (!valid)
        Line().str("d3d12_xs.dll: descriptor-table handle is outside the bound heap").emit();
}

// 39 SetComputeRoot32BitConstants (public 35)(param, count, data, offset in words); 37 sets one.
void list_set_compute_root_constants(CommandList* l, uint32_t index, uint32_t count,
                                     const void* data, uint32_t offset) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 39, "SetComputeRoot32BitConstants", &calls, __builtin_return_address(0),
             index, count, offset);
    const RootParam* p = root_param(l, index, 1, "SetComputeRoot32BitConstants");
    if (p == nullptr || data == nullptr || offset + count > p->words)
        return;
    __builtin_memcpy(l->push + p->push_offset + offset * 4, data, count * 4);
    l->root_valid |= uint64_t{1} << index;
}
void list_set_compute_root_constant(CommandList* l, uint32_t index, uint32_t value,
                                    uint32_t offset) {
    list_set_compute_root_constants(l, index, 1, &value, offset);
}

// 41/43/45 SetComputeRoot{ConstantBuffer,ShaderResource,UnorderedAccess}View (public 37/39/41)(param, guest VA).
void set_root_descriptor(CommandList* l, uint32_t index, uint64_t va, uint32_t type,
                         const char* what) {
    const RootParam* p = root_param(l, index, type, what);
    if (p == nullptr)
        return;
    uint64_t device = 0;
    // The view's size is unknown here (root descriptors carry none): one dword must translate,
    // and the rest of the buffer lies in the same import (resources are imported whole).
    const bool ok = va != 0 && va_to_device(va, 4, &device, l->ownership);
    __builtin_memcpy(l->push + p->push_offset, &device, 8);
    l->root_valid =
        ok ? l->root_valid | (uint64_t{1} << index) : l->root_valid & ~(uint64_t{1} << index);
    static constinit uint64_t calls = 0;
    if (!ok || rt::should_log(rt::bump(&calls), 16))
        Line()
            .str("d3d12_xs.dll: ")
            .str(what)
            .kv("index", index)
            .kv("va", va)
            .kv("device", device)
            .str(ok ? "" : " NOT translatable: dispatches using it are refused")
            .emit();
}
void list_set_compute_root_cbv(CommandList* l, uint32_t index, uint64_t va) {
    set_root_descriptor(l, index, va, 2, "SetComputeRootConstantBufferView");
}
void list_set_compute_root_srv(CommandList* l, uint32_t index, uint64_t va) {
    set_root_descriptor(l, index, va, 3, "SetComputeRootShaderResourceView");
}
void list_set_compute_root_uav(CommandList* l, uint32_t index, uint64_t va) {
    set_root_descriptor(l, index, va, 4, "SetComputeRootUnorderedAccessView");
}

// ---- RDNA2 compute at Dispatch (Helios, RAI-14) ---------------------------------------------
//
// With D3D12XS_RDNA_COMPUTE=1 (off by default), a Dispatch with an ISA compute pipeline (slot 67)
// bound runs its translated stage (pipeline.cpp isa_compute_prepare: VkPipeline with the user
// SGPRs as push words 0..31 and guest addresses through the VA table). The title's ABI, as the
// dispatched programs show it (boot t5-setup: 311b9e5f 1558 of 1560 dispatches, 69d96b2f,
// 653c7925; all translate): RSRC2 gives 6 user SGPRs, the code reads only s5, as a 32-bit
// pointer to a table of descriptors (s_mov_b32 s10, s5; s_mov_b32 s11, 0; s_load_dwordx8 /
// _dwordx4 at 0x00, 0x20, 0x40, 0x60), and the stage's metadata lists exactly those entries,
// each with the root parameter whose table it is in and the user SGPR receiving that table
// (IsaTableRecord: param p in s(4 + p); 311b9e5f: param 1 in s5, and its dispatches set root
// parameters 0 and 1, both tables: boot rdna-compute-on). GPU descriptor handles are title
// addresses of AMD descriptors (descriptor_heap.cpp), so the SGPR gets the low 32 bits of the
// table argument. HYPOTHESIS (checked at every Dispatch, refused when it does not hold): every
// user SGPR the program reads before writing it is one the records name, its root parameter is
// a descriptor table that is set, and every listed entry is a descriptor this path can give the
// GPU (a V#, a linear T# the translator addresses, or a null descriptor the heap's canonical
// entry says is null). Programs reading other user SGPRs (root constants) are refused.
// Guest memory a dispatch reaches (the tables, each V#'s range, each T#'s level 0) is imported
// for the recording (held until it retires). Refusals are counted per reason and logged.
bool rdna_compute_enabled() {
    static constinit int on = 0; // 0 unknown, 1 off, 2 on
    if (on == 0) {
        char v[4] = {};
        on = GetEnvironmentVariableA("D3D12XS_RDNA_COMPUTE", v, sizeof v) == 1 && v[0] == '1' ? 2 : 1;
    }
    return on == 2;
}

struct DispatchRefusal {
    const char* why; // a string literal, compared by address
    uint64_t count;
};
constinit DispatchRefusal g_dispatch_refusals[48] = {};
constinit void* g_dispatch_refusals_lock = nullptr;
void rdna_dispatch_refused(const char* why, uint64_t code, uint64_t a = 0, uint64_t b = 0) {
    AcquireSRWLockExclusive(&g_dispatch_refusals_lock);
    uint64_t count = 0;
    for (DispatchRefusal& r : g_dispatch_refusals)
        if (r.why == why || r.why == nullptr) {
            r.why = why;
            count = ++r.count;
            break;
        }
    ReleaseSRWLockExclusive(&g_dispatch_refusals_lock);
    if (count == 0 || rt::should_log(count, 16))
        Line().str("d3d12_xs.dll: RDNA dispatch refused: ").str(why).kv("reason_count", count)
            .kv("code", code).kv("a", a).kv("b", b).emit();
}

// Linear-image formats the translator's image_load / image_store address (translate.cpp
// emit_image): bytes per texel, 0 for any other format.
uint32_t emulated_texel_bytes(uint32_t format) {
    return format == 1                                    ? 1
           : format == 20 || format == 22 || format == 56 ? 4
           : format == 71                                 ? 8
           : format == 77                                 ? 16
                                                          : 0;
}

// Checks one table entry and imports the guest memory it describes. Null when it is usable.
const char* rdna_table_entry(CommandList* l, const IsaTableRecord& rec, uint64_t at, const uint32_t* w) {
    bool zero = true;
    for (uint32_t k = 0; k < rec.dwords; ++k)
        zero &= w[k] == 0;
    if (zero) {
        // Null only when the heap says so: a view of a resource whose bytes stayed zero (an
        // encoder gap) would otherwise read 0 and drop stores silently.
        CanonicalDescriptor c{};
        const bool known = heap_snapshot(l->descriptor_heaps[0], at, &c);
        if (known && (c.kind == DescriptorKind::null_srv || c.kind == DescriptorKind::null_uav))
            return nullptr;
        return rec.kind == 0x303 ? "a UAV the program uses has zero descriptor bytes (view not encoded or not a null view)"
                                 : "an SRV / CBV the program uses has zero descriptor bytes (view not encoded or not a null view)";
    }
    if (rec.dwords == 4) { // V#: base 48 bits, stride, records (bytes when the stride is 0)
        const uint64_t base = w[0] | (uint64_t{w[1] & 0xffff} << 32);
        const uint64_t stride = (w[1] >> 16) & 0x3fff;
        const uint64_t bytes = stride != 0 ? stride * w[2] : w[2];
        if (bytes == 0)
            return nullptr; // never dereferenced: every access is out of range
        return base != 0 && va_import_guest(base, bytes, l->ownership) ? nullptr
                                                                       : "buffer memory of a V# is not importable";
    }
    // T#: level 0 of a linear image (the translator's emulation; tiled layouts read 0).
    const uint64_t base = (w[0] | (uint64_t{w[1] & 0xff} << 32)) << 8;
    const uint32_t format = (w[1] >> 20) & 0x1ff;
    const uint64_t width = (((w[1] >> 30) & 3) | (w[2] & 0x3fff) << 2) + 1, height = ((w[2] >> 14) & 0x3fff) + 1;
    const uint32_t type = w[3] >> 28, sw_mode = (w[3] >> 20) & 0x1f;
    const uint64_t depth = type == 10 || type == 13 ? (w[4] & 0x1fff) + 1 : 1; // 3D, 2D array
    if (sw_mode != 0)
        return "a T# the program uses is tiled (the translator addresses linear images only)";
    if (emulated_texel_bytes(format) == 0)
        return "a T# the program uses has a format the translator's image_load / image_store does not address";
    const uint64_t bytes = width * height * depth * emulated_texel_bytes(format);
    return base != 0 && va_import_guest(base, bytes, l->ownership) ? nullptr
                                                                   : "texel memory of a T# is not importable";
}

// Diagnostic (D3D12XS_RDNA_DISPATCH_DUMP=1, off by default): the inputs of dispatches 1, 64 and
// 512 of each program, as dump_blob kind "tx-dispatch" (D3D12XS_IMAGE_DUMP, else
// D3D12XS_SHADER_DUMP), for running the program on the CPU interpreter with the title's data
// (RAI-14). Read at record time: memory the title or the GPU writes later is not in it. Layout
// (u32): 0x44434452 'RDCD', 1, code hash lo, hi, x, y, z, user SGPR count, push words [32],
// record count; per record: kind, offset, dwords, param, sgpr, entry [8], va lo, hi, bytes, then
// `bytes` of guest memory (padded to 4): the V#'s range or the T#'s level 0 (linear), up to 4 MiB
// (0 bytes when not readable or not addressable).
void rdna_dispatch_dump(const IsaCompute& c, const uint32_t* push, uint32_t x, uint32_t y, uint32_t z) {
    static constinit int on = 0; // 0 unknown, 1 off, 2 on
    if (on == 0) {
        char v[4] = {};
        on = GetEnvironmentVariableA("D3D12XS_RDNA_DISPATCH_DUMP", v, sizeof v) == 1 && v[0] == '1' ? 2 : 1;
    }
    if (on != 2)
        return;
    static constinit uint64_t codes[32] = {};
    static constinit uint32_t counts[32] = {};
    static constinit void* lock = nullptr;
    AcquireSRWLockExclusive(&lock);
    uint32_t n = 0;
    for (uint32_t i = 0; i < 32; ++i)
        if (codes[i] == c.code_hash || codes[i] == 0) {
            codes[i] = c.code_hash;
            n = ++counts[i];
            break;
        }
    ReleaseSRWLockExclusive(&lock);
    if (n != 1 && n != 64 && n != 512)
        return;
    constexpr uint64_t kCap = 4u << 20;
    uint64_t va[kIsaMaxTableRecords] = {}, bytes[kIsaMaxTableRecords] = {};
    uint32_t entry[kIsaMaxTableRecords][8] = {};
    uint64_t total = (8 + 32 + 1) * 4;
    for (uint32_t i = 0; i < c.record_count; ++i) {
        const IsaTableRecord& rec = c.records[i];
        const uint64_t at = push[rec.sgpr] + rec.offset * 4ull;
        uint32_t* w = entry[i];
        if (push[rec.sgpr] != 0 && read_guest_memory(at, w, rec.dwords * 4ull)) {
            if (rec.dwords == 4) {
                const uint64_t stride = (w[1] >> 16) & 0x3fff;
                va[i] = w[0] | (uint64_t{w[1] & 0xffff} << 32);
                bytes[i] = stride != 0 ? stride * w[2] : w[2];
            } else if (((w[3] >> 20) & 0x1f) == 0) {
                const uint32_t format = (w[1] >> 20) & 0x1ff, type = w[3] >> 28;
                const uint64_t width = (((w[1] >> 30) & 3) | (w[2] & 0x3fff) << 2) + 1;
                const uint64_t height = ((w[2] >> 14) & 0x3fff) + 1;
                const uint64_t depth = type == 10 || type == 13 ? (w[4] & 0x1fff) + 1 : 1;
                va[i] = (w[0] | (uint64_t{w[1] & 0xff} << 32)) << 8;
                bytes[i] = width * height * depth * emulated_texel_bytes(format);
            }
            if (va[i] == 0)
                bytes[i] = 0;
            if (bytes[i] > kCap)
                bytes[i] = kCap;
        }
        total += (5 + 8 + 3) * 4 + ((bytes[i] + 3) & ~3ull);
    }
    auto* out = static_cast<uint32_t*>(HeapAlloc(GetProcessHeap(), 8, total));
    if (out == nullptr)
        return;
    uint32_t at = 0;
    const uint32_t head[8] = {0x44434452u, 1, static_cast<uint32_t>(c.code_hash), static_cast<uint32_t>(c.code_hash >> 32),
                              x, y, z, c.user_sgprs};
    __builtin_memcpy(out, head, sizeof head);
    at = 8;
    __builtin_memcpy(out + at, push, 32 * 4);
    at += 32;
    out[at++] = c.record_count;
    for (uint32_t i = 0; i < c.record_count; ++i) {
        const IsaTableRecord& rec = c.records[i];
        const uint32_t meta[5] = {rec.kind, rec.offset, rec.dwords, rec.param, rec.sgpr};
        __builtin_memcpy(out + at, meta, sizeof meta);
        at += 5;
        __builtin_memcpy(out + at, entry[i], 32);
        at += 8;
        uint64_t got = bytes[i];
        if (got != 0 && !read_guest_memory(va[i], out + at + 3, got))
            got = 0; // not readable as a whole: recorded as absent
        out[at] = static_cast<uint32_t>(va[i]);
        out[at + 1] = static_cast<uint32_t>(va[i] >> 32);
        out[at + 2] = static_cast<uint32_t>(got);
        at += 3 + static_cast<uint32_t>((got + 3) / 4);
    }
    const uint64_t h = dump_blob("tx-dispatch", out, at * 4ull);
    HeapFree(GetProcessHeap(), 0, out);
    Line().str("d3d12_xs.dll: RDNA dispatch inputs dumped").kv("code", c.code_hash).kv("dispatch", n)
        .kv("x", x).kv("y", y).kv("z", z).kv("blob", h).kv("bytes", at * 4ull).emit();
}

// Diagnostic: the root arguments and table entries of the first dispatch of each program (before
// the entries are checked, so refused dispatches show them too).
void rdna_dispatch_trace(const CommandList* l, const IsaCompute& c, const uint32_t* push) {
    static constinit uint64_t seen[64] = {};
    static constinit uint32_t seen_n = 0;
    static constinit void* lock = nullptr;
    AcquireSRWLockExclusive(&lock);
    bool known = false;
    for (uint32_t i = 0; i < seen_n; ++i)
        known |= seen[i] == c.code_hash;
    if (!known && seen_n < 64)
        seen[seen_n++] = c.code_hash;
    ReleaseSRWLockExclusive(&lock);
    if (known)
        return;
    const RootLayout* r = l->compute_root;
    Line ln;
    ln.str("d3d12_xs.dll: RDNA dispatch inputs").kv("code", c.code_hash).kv("user_sgprs", c.user_sgprs)
        .kv("user_reads", c.user_sgpr_reads).kv("root_valid", l->root_valid);
    for (uint32_t i = 0; r != nullptr && i < r->param_count && i < 8; ++i) {
        ln.str(" p").dec(i).str("=").dec(r->params[i].type);
        if (r->params[i].type == 0)
            ln.str(":").hex(l->descriptor_tables[i]);
    }
    for (uint32_t i = 4; i < 8; ++i)
        ln.str(" s").dec(i).str("=").hex(push[i]);
    ln.emit();
    for (uint32_t i = 0; i < c.record_count; ++i) {
        uint32_t w[8] = {};
        const IsaTableRecord& rec = c.records[i];
        const uint64_t at = push[rec.sgpr] + rec.offset * 4ull;
        Line e;
        e.str("d3d12_xs.dll: RDNA dispatch table entry").kv("kind", rec.kind).kv("param", rec.param)
            .kv("offset", rec.offset).kv("at", at);
        CanonicalDescriptor cd{};
        if (heap_snapshot(l->descriptor_heaps[0], at, &cd))
            e.kv("canonical_kind", static_cast<uint32_t>(cd.kind));
        if (push[rec.sgpr] != 0 && read_guest_memory(at, w, rec.dwords * 4ull))
            for (uint32_t k = 0; k < rec.dwords; ++k)
                e.str(" ").hex_digits(w[k], 8);
        else
            e.str(" (not readable)");
        e.emit();
    }
}

void rdna_dispatch(CommandList* l, uint32_t x, uint32_t y, uint32_t z) {
    const uint64_t code = isa_pipeline_code_hash(l->compute_isa, 0);
    IsaCompute c{};
    const char* why = nullptr;
    char message[160] = {};
    if (!l->recording)
        return rdna_dispatch_refused("closed list", code);
    if (!isa_compute_prepare(l->compute_isa, &c, &why, message, sizeof message))
        return rdna_dispatch_refused(why != nullptr ? why : "compute stage not runnable", code);
    const uint32_t user_mask = c.user_sgprs >= 32 ? ~0u : (1u << c.user_sgprs) - 1;
    const uint32_t reads = c.user_sgpr_reads & user_mask;
    uint32_t push[kIsaComputePushBytes / 4] = {};
    uint32_t supplied = 0;
    const RootLayout* r = l->compute_root;
    for (uint32_t i = 0; i < c.record_count; ++i) {
        const IsaTableRecord& rec = c.records[i];
        if (r == nullptr)
            return rdna_dispatch_refused("no compute root signature for the descriptor tables", code);
        if (rec.param >= r->param_count || rec.param >= 64 || r->params[rec.param].type != 0)
            return rdna_dispatch_refused("a table record's root parameter is not a descriptor table", code,
                                         rec.param, r->param_count);
        if (((l->root_valid >> rec.param) & 1) == 0)
            return rdna_dispatch_refused("a table record's root parameter is not set", code, rec.param);
        const uint64_t table = l->descriptor_tables[rec.param];
        if ((table >> 32) != 0)
            return rdna_dispatch_refused("descriptor-table address does not fit the 32-bit table SGPR", code, table);
        push[rec.sgpr] = static_cast<uint32_t>(table);
        supplied |= 1u << rec.sgpr;
    }
    if ((reads & ~supplied) != 0)
        return rdna_dispatch_refused("program reads user SGPRs no table record supplies (root constants?)", code,
                                     reads, supplied);
    rdna_dispatch_trace(l, c, push);
    rdna_dispatch_dump(c, push, x, y, z);
    for (uint32_t i = 0; i < c.record_count; ++i) { // each table, as far as its records reach
        uint32_t bytes = 0;
        for (uint32_t k = 0; k < c.record_count; ++k)
            if (c.records[k].sgpr == c.records[i].sgpr && (c.records[k].offset + c.records[k].dwords) * 4 > bytes)
                bytes = (c.records[k].offset + c.records[k].dwords) * 4;
        if (!va_import_guest(push[c.records[i].sgpr], bytes, l->ownership))
            return rdna_dispatch_refused("descriptor table memory is not importable", code, push[c.records[i].sgpr], bytes);
    }
    for (uint32_t i = 0; i < c.record_count; ++i) {
        uint32_t w[8] = {};
        const uint64_t at = push[c.records[i].sgpr] + c.records[i].offset * 4ull;
        if (!read_guest_memory(at, w, c.records[i].dwords * 4ull))
            return rdna_dispatch_refused("descriptor table is not readable", code, at);
        if (const char* bad = rdna_table_entry(l, c.records[i], at, w); bad != nullptr)
            return rdna_dispatch_refused(bad, code, c.records[i].kind, c.records[i].offset);
    }
    const auto& b = vkb::get();
    l->ownership->indirect_addresses = true;
    if (!recording_hold(l->ownership, l->compute_isa) || !retain_gpu_allocations(l->ownership))
        return rdna_dispatch_refused("recording could not hold the pipeline or the guest memory", code);
    b.cmd_bind_pipeline(l->cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipeline);
    b.cmd_push_constants(l->cb, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
    b.cmd_dispatch(l->cb, x, y, z);
    stats::add(stats::kDispatches);
    static constinit uint64_t recorded = 0;
    if (rt::should_log(rt::bump(&recorded), 16))
        Line().str("d3d12_xs.dll: RDNA dispatch recorded").kv("code", code).kv("x", x).kv("y", y).kv("z", z)
            .kv("s5", push[5]).kv("recorded", recorded).emit();
}

// 14 Dispatch: binds the pipeline, pushes the whole root block, dispatches. Refused (logged,
// nothing recorded) without a runnable pipeline, with a mismatched root signature, or with a root
// parameter never set or not translatable. An ISA compute pipeline runs on the RDNA path above
// when D3D12XS_RDNA_COMPUTE=1.
void list_dispatch(CommandList* l, uint32_t x, uint32_t y, uint32_t z) {
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    VkPipeline pipeline = VK_NULL_HANDLE;
    const RootLayout* pso_root = nullptr;
    if (graphics_active(l)) { l->ownership->valid = false; return; }
    if (l->compute_isa != nullptr && l->compute_pso == nullptr && rdna_compute_enabled())
        return rdna_dispatch(l, x, y, z);
    const bool has_pso = compute_pipeline_info(l->compute_pso, &pipeline, &pso_root);
    const RootLayout* r = l->compute_root;
    const uint64_t need =
        r == nullptr ? 0 : (r->param_count >= 64 ? ~0ull : (uint64_t{1} << r->param_count) - 1);
    const char* refuse =
        !l->recording                            ? "closed list"
        : !has_pso || pipeline == VK_NULL_HANDLE ? "no runnable compute pipeline"
        : r == nullptr || pso_root != r          ? "root signature does not match the pipeline's"
        : (l->root_valid & need) != need         ? "root parameter not set or not translatable"
                                                 : nullptr;
    if (refuse != nullptr || rt::should_log(n, 16))
        Line()
            .str("d3d12_xs.dll: Dispatch #")
            .dec(n)
            .kv("x", x)
            .kv("y", y)
            .kv("z", z)
            .kv("root_valid", l->root_valid)
            .kv("pso", reinterpret_cast<uint64_t>(l->compute_pso))
            .kv("isa_code", isa_pipeline_code_hash(l->compute_isa, 0))
            .str(refuse != nullptr ? " REFUSED: " : "")
            .str(refuse != nullptr ? refuse : "")
            .emit();
    if (refuse != nullptr)
        return;
    const auto& b = vkb::get();
    l->ownership->indirect_addresses = true;
    if (!bind_compute_tables(l) || !retain_gpu_allocations(l->ownership))
        return;
    b.cmd_bind_pipeline(l->cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    if (r->push_bytes != 0)
        b.cmd_push_constants(l->cb, r->layout, VK_SHADER_STAGE_ALL, 0, r->push_bytes, l->push);
    b.cmd_dispatch(l->cb, x, y, z);
    stats::add(stats::kDispatches);
}

// Console slot 80 (x, y, z, flags): dispatch with console flags (XboxBvhBuilder passes 0x20 and
// 0x8020); the flags' meaning is unknown and logged; the dispatch itself is slot 14's.
void list_dispatch_x(CommandList* l, uint32_t x, uint32_t y, uint32_t z, uint32_t flags) {
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 16))
        Line().str("d3d12_xs.dll: console dispatch (slot 80)").kv("flags", flags).emit();
    list_dispatch(l, x, y, z);
}

// Console slot 129 (x, y, z): a mesh-shader dispatch, HYPOTHESIS: DispatchMesh(x, y, z). The title's
// wrapper exe+0x14555e640 flushes its graphics state (exe+0x140032520, as before its draws) and
// tail-calls slot 129 with (count, 1, 1), count = max(1, n) * (object[+8] & 0x7fff); the pipeline
// bound before it is a one-stage ISA graphics pipeline (no vertex stage) drawing into a depth-only
// target (boot m1a, 804.8 s, 49 s after the legal terms: 0x5c groups, the 2048x2048 R32G8X24 view
// cleared just before). There is no mesh-shader path: refused like any RDNA draw the layer cannot
// record (counted in rdna_draws_refused with its reason), so nothing is drawn and the list stays
// usable. The stub it replaces ended the boot (exit 86).
void list_dispatch_mesh(CommandList* l, uint32_t x, uint32_t y, uint32_t z) {
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 16))
        Line()
            .str("d3d12_xs.dll: console mesh dispatch (slot 129) #")
            .dec(n)
            .kv("x", x)
            .kv("y", y)
            .kv("z", z)
            .kv("recording", l->recording ? 1u : 0u)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .str(" REFUSED: no mesh-shader path")
            .emit();
    stats::add(stats::kRdnaDrawsRefused);
    stats::note_refusal("mesh dispatch (console slot 129): no mesh-shader path");
}

// Console slot 101 (id, enable): a list state toggle around batches of clears. The title's clear
// routine (exe+0x1450a5e80 region, boot m1d at 341 s) counts the clears it will issue (render
// targets + depth) and, when there are 3 or more, calls slot 101(2, 1), then its
// ClearRenderTargetView (slot 52) and ClearDepthStencilView (slot 51) calls, then slot 101(2, 0)
// (exe+0x1450a6651, exe+0x1450a666a). The clears are recorded by their own slots; what the toggle
// changes on the console is unknown (a clear or performance hint: HYPOTHESIS), so it is logged
// and ignored. The stub it replaces ended the boot (exit 86).
void list_toggle_101(CommandList* l, uint32_t id, uint32_t enable) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 101, "state toggle around clears (ignored)", &calls, __builtin_return_address(0), id,
             enable);
}

// Console slot 61: ExecuteIndirect(signature, max commands, argument buffer, argument offset,
// count buffer, count offset), from the call shape (boot m1g, 385.6 s, 79 s after the legal
// terms): exe+0x14248cbba passes the signature object at exe+0x1475e75f0, 1, a resource,
// (resource offset + n), null, 0, after the same state flush as its draws. The title creates five
// signatures at start (draw, draw indexed, console type 105, dispatch, dispatch mesh). No indirect
// path yet: the command is refused by its argument type, counted with the RDNA draw refusals, and
// nothing is recorded. The stub it replaces ended the boot (exit 86).
void list_execute_indirect(CommandList* l, const void* signature, uint32_t max_commands, void* arguments,
                           uint64_t argument_offset, void* count, uint64_t count_offset) {
    uint32_t stride = 0, num_arguments = 0, type = ~0u;
    const bool ours = command_signature_info(signature, &stride, &num_arguments, &type);
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 16))
        Line()
            .str("d3d12_xs.dll: console ExecuteIndirect (slot 61) #")
            .dec(n)
            .kv("type", ours ? type : ~0u)
            .kv("arguments", num_arguments)
            .kv("stride", stride)
            .kv("max_commands", max_commands)
            .kv("argument_buffer", reinterpret_cast<uint64_t>(arguments))
            .kv("argument_offset", argument_offset)
            .kv("count_buffer", reinterpret_cast<uint64_t>(count))
            .kv("count_offset", count_offset)
            .kv("recording", l->recording ? 1u : 0u)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .str(" REFUSED: no indirect path")
            .emit();
    stats::add(stats::kRdnaDrawsRefused);
    stats::note_refusal(!ours        ? "ExecuteIndirect (console slot 61): not one of our signatures"
                        : type == 0  ? "ExecuteIndirect (console slot 61) draw: no indirect path"
                        : type == 1  ? "ExecuteIndirect (console slot 61) draw indexed: no indirect path"
                        : type == 2  ? "ExecuteIndirect (console slot 61) dispatch: no indirect path"
                        : type == 10 ? "ExecuteIndirect (console slot 61) dispatch mesh: no indirect path"
                                     : "ExecuteIndirect (console slot 61) other argument type: no indirect path");
}

// Console slot 85: CopyTextureRegion(dst, x, y, z, src, src_box, flags), HYPOTHESIS from the call
// shape (boot m1c, 361.4 s, right after the first mesh dispatches): exe+0x1404f49b7 passes two
// D3D12_TEXTURE_COPY_LOCATIONs built by exe+0x14555e9e0 (resource +0, type +8: 0 subresource
// index at +0x10, 1 placed footprint {offset +0x10, format +0x18, width, height, depth, row pitch
// +0x28} whose pitch comes from XG GetResourceLayout), DstX/DstY from its record, DstZ 0, the
// source box or null (whole subresource), and a trailing 0 (console flags?). No texture copy
// path yet: decoded, logged and NOT recorded (the destination keeps its contents). The stub it
// replaces ended the boot (exit 86).
struct CopyLocation { // D3D12_TEXTURE_COPY_LOCATION
    void* resource;
    uint32_t type; // 0 SUBRESOURCE_INDEX, 1 PLACED_FOOTPRINT
    uint32_t pad;
    union {
        uint32_t subresource;
        struct {
            uint64_t offset;
            uint32_t format, width, height, depth, row_pitch;
        } footprint;
    };
};
static_assert(sizeof(CopyLocation) == 0x30);

void list_copy_texture_region_x(CommandList* l, const CopyLocation* dst, uint32_t x, uint32_t y, uint32_t z,
                                const CopyLocation* src, const uint32_t* box, uint32_t flags) {
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (!rt::should_log(n, 16))
        return;
    const auto describe = [](Line& line, const char* side, const CopyLocation* c) {
        ResourceDesc d{};
        uint64_t address = 0;
        line.str(" ").str(side);
        if (c == nullptr || !resource_info(c->resource, &address, &d)) {
            line.str("=unknown");
            return;
        }
        line.kv("type", c->type)
            .kv("dim", d.dimension)
            .kv("width", d.width)
            .kv("height", d.height)
            .kv("mips", d.mip_levels)
            .kv("format", d.format)
            .kv("address", address);
        if (c->type == 0)
            line.kv("subresource", c->subresource);
        else
            line.kv("fp_offset", c->footprint.offset)
                .kv("fp_format", c->footprint.format)
                .kv("fp_width", c->footprint.width)
                .kv("fp_height", c->footprint.height)
                .kv("fp_pitch", c->footprint.row_pitch);
    };
    Line line;
    line.str("d3d12_xs.dll: console CopyTextureRegion (slot 85) #").dec(n).kv("x", x).kv("y", y).kv("z", z);
    describe(line, "dst", dst);
    describe(line, "src", src);
    if (box != nullptr)
        line.kv("box_l", box[0]).kv("box_t", box[1]).kv("box_r", box[3]).kv("box_b", box[4]);
    line.kv("flags", flags)
        .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
        .str(" NOT RECORDED: no texture copy path")
        .emit();
}

// Console slot 86: CopyResource(dst, src, flags), HYPOTHESIS from the call shape (boot a2,
// 458 s, 75 s after the legal terms): the title's copy dispatcher (exe+0x1404f4b3b) chooses
// between slot 15 (CopyBufferRegion), slot 85 (CopyTextureRegion with two copy locations) and
// this call with two resource objects and a trailing 0 (the same console flags argument as slot
// 85). Buffers are copied whole through CopyBufferRegion (the smaller width); textures have no
// copy path yet: logged and NOT recorded, like slot 85. The stub it replaces ended the boot.
void list_copy_resource_x(CommandList* l, void* dst, void* src, uint32_t flags) {
    ResourceDesc dd{}, sd{};
    uint64_t da = 0, sa = 0;
    const bool known = resource_info(dst, &da, &dd) && resource_info(src, &sa, &sd);
    if (known && dd.dimension == 1 && sd.dimension == 1 && flags == 0) {
        list_copy_buffer_region(l, dst, 0, src, 0, dd.width < sd.width ? dd.width : sd.width);
        return;
    }
    static constinit uint64_t calls = 0;
    if (!rt::should_log(rt::bump(&calls), 16))
        return;
    Line line;
    line.str("d3d12_xs.dll: console CopyResource (slot 86)");
    if (known)
        line.kv("dst_dim", dd.dimension).kv("dst_format", dd.format).kv("dst_width", dd.width)
            .kv("dst_height", dd.height).kv("dst_address", da)
            .kv("src_dim", sd.dimension).kv("src_format", sd.format).kv("src_width", sd.width)
            .kv("src_height", sd.height).kv("src_address", sa);
    else
        line.str(" unknown resource");
    line.kv("flags", flags).kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
        .str(" NOT RECORDED: no texture copy path").emit();
}

// Console slot 148: (bytes, alignment) -> memory of the list's allocator, from XboxBvhBuilder.dll
// (+0x20ec9, boot a9 466.9 s): it asks for n * 40 bytes aligned to 16, writes the returned
// address into its dispatch arguments as a GPU address, and on null throws E_FAIL (OutputDebug
// string, then its HRESULT raise). The console returns command-buffer memory, CPU address == GPU
// address; here: allocator_transient(), valid until the allocator's Reset. HYPOTHESIS: the third
// argument (a pointer, not read by the caller afterwards) is not used; it is logged.
void* list_allocate_transient_x(CommandList* l, uint64_t bytes, uint64_t align, const void* third) {
    void* p = allocator_transient(l->allocator, bytes, align);
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 16) || p == nullptr)
        Line().str("d3d12_xs.dll: console list slot 148 (transient memory)").kv("bytes", bytes)
            .kv("align", align).kv("third", reinterpret_cast<uint64_t>(third)).kv("address", reinterpret_cast<uint64_t>(p))
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0))).emit();
    return p;
}

// Console slot 28: (query heap, query type, index), HYPOTHESIS: the console's EndQuery (public
// shape EndQuery(heap, type, index); console slots 28-31 sit between public 27 and the +4 shift).
// Boot a12 (458 s, 76 s after the legal terms): the title's wrapper exe+0x144f55040 passes its
// query object's +0x58 (the heap), +0x68 (the type) and an index from its own slot allocator
// (exe+0x144f550c0). Query recording is not implemented (query.cpp): the call is checked (a heap
// of ours, index in range), logged and NOT recorded, so a later resolve reads nothing written.
void list_end_query_x(CommandList* l, void* heap, uint32_t type, uint32_t index) {
    uint32_t heap_type = 0, count = 0;
    const bool ours = query_heap_info(heap, &heap_type, &count);
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 16) || !ours || index >= count)
        Line().str("d3d12_xs.dll: console query end (slot 28)").kv("heap", reinterpret_cast<uint64_t>(heap))
            .kv("ours", ours).kv("heap_type", heap_type).kv("count", count).kv("type", type).kv("index", index)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .str(" NOT RECORDED: no query path").emit();
    (void)l;
}

// 26 ResourceBarrier(count, barriers): a full barrier (ADR-0003, correctness first).
void list_resource_barrier(CommandList* l, uint32_t count, const void* barriers) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 26, "ResourceBarrier -> full barrier", &calls, __builtin_return_address(0),
             count, reinterpret_cast<uint64_t>(barriers));
    full_barrier(l);
}

} // namespace

void list_setup() {
    init_vtable(g_vt_list, "console-command-list(vtable-first)");
    g_vt_list[6] = reinterpret_cast<void*>(&object_set_name);
    g_vt_list[0] = reinterpret_cast<void*>(&list_query_interface);
    g_vt_list[1] = reinterpret_cast<void*>(&list_add_ref);
    g_vt_list[2] = reinterpret_cast<void*>(&list_release);
    g_vt_list[7] = reinterpret_cast<void*>(&list_get_device);
    g_vt_list[8] = reinterpret_cast<void*>(&list_get_type);
    g_vt_list[9] = reinterpret_cast<void*>(&list_close);
    g_vt_list[10] = reinterpret_cast<void*>(&list_reset);
    g_vt_list[13] = reinterpret_cast<void*>(&graphics_draw_indexed);
    g_vt_list[15] = reinterpret_cast<void*>(&list_copy_buffer_region);
    g_vt_list[14] = reinterpret_cast<void*>(&list_dispatch);
    // Public prefix call shapes, tested independently; console title compatibility remains partial.
    rdna_setup(g_vt_list);
    g_vt_list[25] = reinterpret_cast<void*>(&list_set_pipeline_state);
    g_vt_list[26] = reinterpret_cast<void*>(&list_resource_barrier);
    g_vt_list[33] = reinterpret_cast<void*>(&list_set_compute_root_signature);
    g_vt_list[35] = reinterpret_cast<void*>(&list_set_compute_root_table);
    g_vt_list[37] = reinterpret_cast<void*>(&list_set_compute_root_constant);
    g_vt_list[39] = reinterpret_cast<void*>(&list_set_compute_root_constants);
    g_vt_list[41] = reinterpret_cast<void*>(&list_set_compute_root_cbv);
    g_vt_list[43] = reinterpret_cast<void*>(&list_set_compute_root_srv);
    g_vt_list[45] = reinterpret_cast<void*>(&list_set_compute_root_uav);
    g_vt_list[80] = reinterpret_cast<void*>(&list_dispatch_x);
    g_vt_list[61] = reinterpret_cast<void*>(&list_execute_indirect);
    g_vt_list[85] = reinterpret_cast<void*>(&list_copy_texture_region_x);
    g_vt_list[86] = reinterpret_cast<void*>(&list_copy_resource_x);
    g_vt_list[28] = reinterpret_cast<void*>(&list_end_query_x);
    g_vt_list[148] = reinterpret_cast<void*>(&list_allocate_transient_x);
    g_vt_list[101] = reinterpret_cast<void*>(&list_toggle_101);
    g_vt_list[129] = reinterpret_cast<void*>(&list_dispatch_mesh);
    g_vt_list[131] = reinterpret_cast<void*>(&list_sync_131);
    g_vt_list[132] = reinterpret_cast<void*>(&list_sync_132);
    g_vt_list[139] = reinterpret_cast<void*>(&list_reset_x);
    g_vt_list[32] = reinterpret_cast<void*>(&list_set_descriptor_heaps);
    g_vt_list[62] = reinterpret_cast<void*>(&list_copy_bytes);
    g_vt_list[71] = reinterpret_cast<void*>(&list_write_value);
    g_vt_list[72] = reinterpret_cast<void*>(&list_write_timestamp);
    g_vt_list[146] = reinterpret_cast<void*>(&list_barrier);
    g_vt_list[51] = reinterpret_cast<void*>(&list_clear_dsv);
    g_vt_list[52] = reinterpret_cast<void*>(&list_clear_rtv);
    g_vt_list[74] = reinterpret_cast<void*>(&list_write_value64);
}

HRESULT create_command_list(const void* desc, CommandAllocator* allocator, void* pso,
                            const void* riid, void** out) {
    void* caller = __builtin_return_address(0);
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (!known_list_iid(riid) || rt::same(riid, rt::kIUnknown)) {
        Line()
            .str("d3d12_xs.dll: CreateCommandList riid=")
            .guid(riid)
            .str(" unknown, stopping")
            .emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateCommandList(console, unknown riid)", caller,
                 reinterpret_cast<uint64_t>(desc), reinterpret_cast<uint64_t>(allocator),
                 reinterpret_cast<uint64_t>(pso), reinterpret_cast<uint64_t>(riid));
    }
    if (allocator == nullptr || desc == nullptr || allocator->recording_count)
        return kInvalidArg;
    if (pso && !graphics_pipeline_known(pso) && !is_final_graphics_pipeline(pso)) {
        VkPipeline pipeline{}; const RootLayout* root=nullptr;
        if(!compute_pipeline_info(pso,&pipeline,&root)) return kInvalidArg;
    }
    const auto* d = static_cast<const uint32_t*>(desc);
    const auto& b = vkb::get();
    VkCommandBuffer cb = allocator_take(allocator);
    if (cb == VK_NULL_HANDLE) {
        Line().str("d3d12_xs.dll: no command buffer from the allocator").emit();
        return kOutOfMemory;
    }
    VkResult r = VK_SUCCESS;
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    r = b.begin_command_buffer(cb, &bi);
    if (r != VK_SUCCESS)
        return kFail; // the buffer stays with the allocator
    auto* l = static_cast<CommandList*>(
        HeapAlloc(GetProcessHeap(), kHeapZeroMemory, sizeof(CommandList)));
    if (l == nullptr) {
        b.end_command_buffer(cb);

        return kOutOfMemory;
    }
    l->ownership = recording_create(allocator);
    if (!l->ownership) {
        b.end_command_buffer(cb);
        HeapFree(GetProcessHeap(), 0, l);
        return kOutOfMemory;
    }
    l->vtable = g_vt_list;
    l->meta = Object{g_vt_list, "d3d12_xs.dll", "console-command-list", &kListIid};
    l->allocator = allocator;
    l->cb = cb;
    graphics_reset(l);
    rdna_reset(l);
    reset_compute_state(l); // zeroed already; explicit for the invariant
    l->type = allocator->type;
    l->refs = 1;
    l->recording = true;
    ++allocator->recording_count;
    stats::add(stats::kListsCreated);
    static constinit uint64_t created = 0;
    if (rt::should_log(rt::bump(&created), 32))
        Line()
            .str("d3d12_xs.dll: command list created")
            .kv("list", reinterpret_cast<uint64_t>(l))
            .kv("type", l->type)
            .kv("desc0", d[0])
            .kv("desc1", d[1])
            .kv("desc2", d[2])
            .kv("desc3", d[3])
            .emit();
    if(pso) list_set_pipeline_state(l,pso);
    *out = l;
    return kOk;
}

} // namespace d3d
