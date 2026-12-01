// d3d12_xs.dll: the console's Direct3D 12. This is our own implementation (MIT), PE32+ with no
// CRT. The architecture is our own D3D12.x -> Vulkan translation
// (docs/porte-pc/10-graficos-progresso.md). This file is the entry layer only: it records what the
// title asks for, and every unimplemented method stops with a diagnostic, so each boot shows the
// next piece to build.
//
// Exports the title imports:
//   D3D12ConfigureVirtualMemoryX(config*)   one argument: a 32-byte structure. ASSUMED: it is
//       accepted and logged; its fields are not interpreted yet (this layer has no
//       GPU-virtual-memory pools to configure). Every call says ASSUMED in the log.
//   D3D12XboxCreateDevice(adapter, params*, riid, void** device)
//       The title passes no adapter, a parameter block and the device interface id
//       {5405c344-d457-444e-b4dd-2366e45aee39}. The block is logged (first 0x60 bytes). The
//       device is a COM object whose methods are all diagnostic slots for now.
//   D3D12SerializeVersionedRootSignature   the public DXBC/RTS0 blob (rootsig.cpp).
//
// Device methods (slot = index in the vtable; the order matches the public ID3D12Device as far
// as the title's arguments show):
//   26 GetCustomHeapProperties(nodeMask, D3D12_HEAP_TYPE) -> D3D12_HEAP_PROPERTIES by value.
//      Observed convention: the return buffer comes in rcx and `this` in rdx. Values follow
//      D3D12's documented mapping for a UMA adapter without cache coherence, the console profile
//      this layer emulates (hypothesis): DEFAULT -> NOT_AVAILABLE/L0, UPLOAD -> WRITE_COMBINE/L0,
//      READBACK -> WRITE_BACK/L0, type CUSTOM, node masks = nodeMask. Other heap types:
//      E_INVALIDARG is not possible (no HRESULT), so they stop with a diagnostic.
//   16 CreateRootSignature(nodeMask, blob, size, riid, out): rootsig.cpp (DXBC/RTS0 blobs).
//   18 CreateShaderResourceView(resource, desc, CPU handle by value),
//   19 CreateUnorderedAccessView(resource, counter, desc, CPU handle),
//   20 CreateRenderTargetView and 21 CreateDepthStencilView(resource, desc, CPU handle):
//      views.cpp. Canonical entries (null or of this layer's resources); guest bytes zero.
//   25 GetResourceAllocationInfo(visibleMask, count, descs) -> D3D12_RESOURCE_ALLOCATION_INFO by
//      value (return buffer in rcx, `this` in rdx): allocation.cpp, an estimate of the console's
//      tiled size (64 KiB swizzle blocks; checked only against the title's render-target budget).
//  127 console: committed resource, the 10-argument CreateCommittedResource3 shape
//      (heap props, heap flags, desc, state, clear, protected session, castable count and list,
//      riid, out): resource.cpp. The layer allocates resource_bound_bytes(desc).
//   27 CreateCommittedResource (public, 7 arguments): the slot 127 path (resource.cpp).
//   39 CreateQueryHeap(desc, riid, out): query.cpp (VkQueryPool; occlusion and timestamps).
//   41 CreateCommandSignature(desc, root signature, riid, out): command_signature.cpp (desc
//      recorded; ExecuteIndirect not implemented).
//   24 CopyDescriptorsSimple(count, dest, src, heap type): views.cpp (guest bytes + canonical).
//   74 console: register a title memory range with the device (address, pages, out): a page
//      pool, ASSUMED (resource.cpp); recorded, not imported yet.
//   86 console: pipeline state stream (CreatePipelineState shape): pipeline.cpp (shaders dumped
//      and translated; no VkPipeline yet).
//   61 console: sampler (console sampler desc, CPU handle): views.cpp (raw desc kept).
//   62 console: compute pipeline (D3D12_COMPUTE_PIPELINE_STATE_DESC*, 0, 0, riid, out):
//      pipeline.cpp. Desc and bytecode recorded; shaders are not translated (cannot run).
//   70 console: SRV of memory described by (resource desc, view struct with the GPU address,
//      CPU handle): views.cpp. Canonical entry only (no AMD guest encoding).
//   71 console: the same for a UAV (views.cpp; buffers get their V#).

#include <stdint.h>

#include <rt/com.hpp>
#include <rt/diag.hpp>
#include <rt/guid.hpp>
#include <rt/hang_dump.hpp>

#include "objects.hpp"
#include "stats.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}

using rt::DWORD;
using rt::Line;
using namespace rt::com;

namespace {

// Device layout contract at offset 0x18 (evidence, exe+0x14247924f..0x142479280): the title reads one
// byte there. Zero: it writes the constant-buffer descriptor itself, inline, as the two qwords
// {0x0010000000000000, 0x0002403c00000000} (the hardware V# words 2..3 template: stride 16, the
// format word the first title draw's V# carries) into its own memory. Non-zero: it calls device
// slot 17 (CreateConstantBufferView) and expects the runtime to write the descriptor. This layer
// builds no descriptors (shaders read the title's RDNA2 descriptors from guest memory), so the
// byte must be 0 and slot 17 stays unimplemented. The field overlays `Object::iid` (the pointer
// to this GUID), hence the 256-byte alignment, and setup() verifies the byte instead of trusting
// the linker. (Boots before 2026-11-28 passed by luck of placement.) The meaning of the byte in the
// console runtime ("descriptors are hardware format"?) is inferred from these two branches only.
alignas(256) constexpr rt::Guid kDeviceIid = rt::guid("5405c344-d457-444e-b4dd-2366e45aee39");
constexpr rt::Guid kCommandQueueIid = rt::guid("0ec870a6-5d7e-4c22-8cfc-5baae07616ed");
constexpr HRESULT kFail = static_cast<HRESULT>(0x80004005);

constinit void* g_vt_device[kSlots] = {};
constinit Object g_device{g_vt_device, "d3d12_xs.dll", "ID3D12Device(x)", &kDeviceIid};

// Logs `n` bytes at `p` as hex dwords, 8 per line.
void dump(const char* what, const void* p, unsigned n) {
    const auto* d = static_cast<const uint32_t*>(p);
    for (unsigned i = 0; i < n / 4; i += 8) {
        Line l;
        l.str("d3d12_xs.dll: ").str(what).str(" +").hex_digits(i * 4, 3).str(":");
        for (unsigned k = i; k < i + 8 && k < n / 4; ++k)
            l.str(" ").hex_digits(d[k], 8);
        l.emit();
    }
}

// D3D12_HEAP_PROPERTIES (public d3d12.h), 20 bytes.
struct HeapProperties {
    uint32_t type;
    uint32_t cpu_page_property;
    uint32_t memory_pool_preference;
    uint32_t creation_node_mask;
    uint32_t visible_node_mask;
};
static_assert(sizeof(HeapProperties) == 20);

HeapProperties* get_custom_heap_properties(HeapProperties* ret, const Object* self,
                                           uint32_t node_mask, uint32_t heap_type) {
    static constinit uint64_t calls = 0;
    log_call(self, 26, "GetCustomHeapProperties", &calls, __builtin_return_address(0), node_mask,
             heap_type, reinterpret_cast<uint64_t>(ret));
    // D3D12_HEAP_TYPE: 1 DEFAULT, 2 UPLOAD, 3 READBACK. D3D12_CPU_PAGE_PROPERTY: 1 NOT_AVAILABLE,
    // 2 WRITE_COMBINE, 3 WRITE_BACK. D3D12_MEMORY_POOL: 1 L0. D3D12_HEAP_TYPE_CUSTOM = 4.
    uint32_t page = 0;
    switch (heap_type) {
    case 1:
        page = 1;
        break;
    case 2:
        page = 2;
        break;
    case 3:
        page = 3;
        break;
    default:
        rt::stub("d3d12_xs.dll", "ID3D12Device::GetCustomHeapProperties(unknown heap type)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(ret),
                 reinterpret_cast<uint64_t>(self), node_mask, heap_type);
    }
    const uint32_t mask = node_mask == 0 ? 1 : node_mask;
    *ret = HeapProperties{4, page, 1, mask, mask};
    return ret;
}

// ---- Command queues -----------------------------------------------------------------------

// D3D12_COMMAND_QUEUE_DESC (public d3d12.h): Type, Priority, Flags, NodeMask.
struct CommandQueueDesc {
    uint32_t type;
    int32_t priority;
    uint32_t flags;
    uint32_t node_mask;
};

constinit void* g_vt_queue[kSlots] = {};

struct CommandQueue {
    Object header; // the title reads the vtable at offset 0
    CommandQueueDesc desc;
    VkQueue vk_queue;
    uint32_t refs;
};

uint32_t queue_add_ref(CommandQueue* q) {
    return __atomic_add_fetch(&q->refs, 1, __ATOMIC_RELAXED);
}

uint32_t queue_release(CommandQueue* q) {
    const uint32_t left = __atomic_sub_fetch(&q->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0)
        HeapFree(GetProcessHeap(), 0, q);
    return left;
}

HRESULT make_command_queue(const Object* self, unsigned slot, const char* method, uint64_t* calls,
                           void* caller, const CommandQueueDesc* desc, const void* riid,
                           void** out) {
    log_call(self, slot, method, calls, caller, desc != nullptr ? desc->type : ~0u,
             desc != nullptr ? desc->node_mask : 0, reinterpret_cast<uint64_t>(out));
    if (out == nullptr || desc == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kCommandQueueIid)) {
        Line()
            .str("d3d12_xs.dll: CreateCommandQueue riid=")
            .guid(riid)
            .str(" unknown, stopping")
            .emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateCommandQueue(unknown riid)", caller,
                 reinterpret_cast<uint64_t>(desc), reinterpret_cast<uint64_t>(riid),
                 reinterpret_cast<uint64_t>(out), 0);
    }
    // D3D12_COMMAND_LIST_TYPE: 0 DIRECT, 2 COMPUTE, 3 COPY. Others (bundle, video, console
    // types) stop until the title shows what they mean.
    if (desc->type != 0 && desc->type != 2 && desc->type != 3) {
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateCommandQueue(queue type)", caller, desc->type,
                 desc->priority, desc->flags, desc->node_mask);
    }
    auto* q = static_cast<CommandQueue*>(HeapAlloc(GetProcessHeap(), 0, sizeof(CommandQueue)));
    if (q == nullptr)
        return kOutOfMemory;
    *q = CommandQueue{{g_vt_queue, "d3d12_xs.dll", "ID3D12CommandQueue", &kCommandQueueIid},
                      *desc,
                      vkb::get().queue,
                      1};
    Line()
        .str("d3d12_xs.dll: command queue created")
        .kv("queue", reinterpret_cast<uint64_t>(q))
        .kv("type", desc->type)
        .kv("priority", static_cast<uint32_t>(desc->priority))
        .kv("flags", desc->flags)
        .kv("node_mask", desc->node_mask)
        .emit();
    *out = q;
    return kOk;
}

HRESULT create_command_queue(const Object* self, const CommandQueueDesc* desc, const void* riid,
                             void** out) {
    static constinit uint64_t calls = 0;
    return make_command_queue(self, 8, "CreateCommandQueue", &calls, __builtin_return_address(0),
                              desc, riid, out);
}

HRESULT create_command_queue_x(const Object* self, const CommandQueueDesc* desc, const void* riid,
                               void** out) {
    static constinit uint64_t calls = 0;
    return make_command_queue(self, 48, "CreateCommandQueue (console slot 48)", &calls,
                              __builtin_return_address(0), desc, riid, out);
}

HRESULT device_create_allocator(const Object* self, uint32_t type, const void* riid, void** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 9, "CreateCommandAllocator", &calls, __builtin_return_address(0), type,
             reinterpret_cast<uint64_t>(out));
    return d3d::create_command_allocator(type, riid, out);
}

HRESULT device_create_list(const Object* self, const void* desc, d3d::CommandAllocator* allocator,
                           void* pso, const void* riid, void** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 73, "CreateCommandList (console slot 73)", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(desc), reinterpret_cast<uint64_t>(allocator),
             reinterpret_cast<uint64_t>(out));
    return d3d::create_command_list(desc, allocator, pso, riid, out);
}

struct FramePacing {
    uint32_t interval_us;
    uint32_t period;
    uint32_t flags;
    uint32_t event_type;
    uint64_t event_offset_us;
};
constinit FramePacing g_pacing{};

HRESULT set_frame_interval(const Object* self, void* output, uint32_t length_us, uint32_t period,
                           uint32_t flags) {
    static constinit uint64_t calls = 0;
    log_call(self, 78, "frame interval (SetFrameIntervalX?)", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(output), length_us, period);
    g_pacing.interval_us = length_us;
    g_pacing.period = period;
    g_pacing.flags = flags;
    return kOk;
}

HRESULT schedule_frame_event(const Object* self, uint32_t type, uint64_t offset_us, void* output,
                             uint32_t flags) {
    static constinit uint64_t calls = 0;
    log_call(self, 79, "frame event (ScheduleFrameEventX?)", &calls, __builtin_return_address(0),
             type, offset_us, reinterpret_cast<uint64_t>(output));
    (void)flags;
    g_pacing.event_type = type;
    g_pacing.event_offset_us = offset_us;
    return kOk;
}

// Device slot 80 (event type, timeout, a, flags, token*) -> HRESULT, next to the frame-pacing
// calls (78 SetFrameInterval, 79 ScheduleFrameEvent). Two call sites (exe+0x142482405 and
// exe+0x142482448): (2, 0xffffffff, 0, 0, &token read from a ring table) and
// (0, 0, 0, 2, &global that was zeroed first), and the title breaks on a negative result.
// HYPOTHESIS: WaitFrameEventX(type, timeout in ms, a, flags, token*). There is no display
// pipeline yet, so the layer keeps a frame clock from the interval of slot 78: type 0 reads the
// current frame and writes its token (a monotonically increasing frame number, never 0) to
// *token; other types wait for the next frame boundary, bounded by the timeout, and report
// DXGI_ERROR_WAIT_TIMEOUT when the timeout is shorter than the wait. Nothing here reflects GPU
// completion: queue_submits is still 0 when this runs.
extern "C" __declspec(dllimport) uint32_t GetTickCount();
extern "C" __declspec(dllimport) void Sleep(DWORD);
constinit uint64_t g_frame_token = 0;
HRESULT wait_frame_event(const Object* self, uint32_t type, uint32_t timeout_ms, uint64_t a,
                         uint32_t flags, uint64_t* token) {
    static constinit uint64_t calls = 0;
    d3d::stats::add(d3d::stats::kFrameEventWaits);
    log_call(self, 80, "frame event wait (WaitFrameEventX?)", &calls, __builtin_return_address(0),
             type, timeout_ms, a);
    if (rt::should_log(calls, 16))
        Line()
            .str("d3d12_xs.dll: device slot 80 flags/token")
            .kv("flags", flags)
            .kv("token", reinterpret_cast<uint64_t>(token))
            .emit();
    if (token == nullptr)
        return kPointer;
    if (type == 0) {
        *token = __atomic_add_fetch(&g_frame_token, 1, __ATOMIC_RELAXED);
        return kOk;
    }
    const uint32_t interval_ms = g_pacing.interval_us != 0 ? (g_pacing.interval_us + 999) / 1000 : 16;
    if (timeout_ms != 0xffffffffu && timeout_ms < interval_ms) {
        if (timeout_ms != 0)
            Sleep(timeout_ms);
        return static_cast<HRESULT>(0x887A0027); // DXGI_ERROR_WAIT_TIMEOUT
    }
    Sleep(interval_ms);
    return kOk;
}

// Device slot 81 (exe+0x142482710, boot s13): (frame token kept 4 frames earlier, 0x11100,
// UINT* count (in: 6), records*), 32-byte records the title walks when the call succeeds with a
// count > 0 (type 0x10000 or 0x1000 at +0, a byte at +8, a value at +0x18). Read as a query of a
// past frame's statistics / events (name and record meaning ASSUMED; no public reference). This
// layer records no per-frame statistics, so it answers S_OK with no records; the title then skips
// them.
HRESULT frame_statistics(const Object* self, uint64_t token, uint32_t flags, uint32_t* count,
                         void* records) {
    static constinit uint64_t calls = 0;
    log_call(self, 81, "frame statistics query (none recorded)", &calls,
             __builtin_return_address(0), token, flags, count != nullptr ? *count : 0);
    (void)records;
    if (count == nullptr)
        return kPointer;
    *count = 0;
    return kOk;
}

uint32_t descriptor_increment(const Object* self, uint32_t type) {
    static constinit uint64_t calls = 0;
    log_call(self, 15, "GetDescriptorHandleIncrementSize", &calls, __builtin_return_address(0),
             type);
    constexpr uint32_t sizes[] = {32, 16, 128, 128,
                                  32}; // CBV_SRV_UAV, SAMPLER, RTV, DSV, console 4
    if (type == 4)
        Line()
            .str("d3d12_xs.dll: GetDescriptorHandleIncrementSize(4) -> 32 (ASSUMED: console heap "
                 "type, size unknown)")
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
    if (type > 4)
        rt::stub("d3d12_xs.dll", "ID3D12Device::GetDescriptorHandleIncrementSize(type)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(self), type, 0, 0);
    return sizes[type];
}

HRESULT device_create_heap(const Object* self, const uint32_t* desc, const void* riid, void** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 14, "CreateDescriptorHeap", &calls, __builtin_return_address(0),
             desc != nullptr ? desc[0] : ~0u, desc != nullptr ? desc[1] : 0,
             desc != nullptr ? desc[2] : 0);
    if (desc == nullptr)
        return kPointer;
    if (desc[0] > 4)
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateDescriptorHeap(heap type)",
                 __builtin_return_address(0), desc[0], desc[1], desc[2], desc[3]);
    constexpr uint32_t sizes[] = {32, 16, 128, 128, 32};
    return d3d::create_descriptor_heap(desc, sizes[desc[0]], riid, out);
}

HRESULT device_placed_resource_x(const Object* self, uint64_t address,
                                 const d3d::ResourceDesc* desc, uint32_t state, const void* clear,
                                 const void* riid, void** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 133, "CreatePlacedResourceX?", &calls, __builtin_return_address(0), address,
             reinterpret_cast<uint64_t>(desc), state);
    return d3d::create_placed_resource_at(address, desc, state, clear, riid, out);
}

// Slot 18: (resource, desc, dest) with the CPU handle by value; returns nothing.
void device_create_srv(const Object* self, const void* resource, const void* desc, uint64_t dest) {
    (void)self;
    d3d::create_shader_resource_view(resource, desc, dest, __builtin_return_address(0));
}

// Slot 19: (resource, counter resource, desc, CPU handle by value on the stack).
void device_create_uav(const Object* self, const void* resource, const void* counter,
                       const void* desc, uint64_t dest) {
    (void)self;
    d3d::create_unordered_access_view(resource, counter, desc, dest, __builtin_return_address(0));
}

// Console slot 70: SRV of title memory described by a resource desc (views.cpp).
void device_create_srv_at_address(const Object* self, const d3d::ResourceDesc* resource_desc,
                                  const void* view, uint64_t dest) {
    (void)self;
    d3d::create_srv_at_address(resource_desc, view, dest, __builtin_return_address(0));
}

// Console slot 71: UAV of memory described by (resource desc, view struct, CPU handle), slot 70's
// UAV twin (views.cpp).
void device_create_uav_at_address(const Object* self, const d3d::ResourceDesc* resource_desc,
                                  const void* view, uint64_t dest) {
    (void)self;
    d3d::create_uav_at_address(resource_desc, view, dest, __builtin_return_address(0));
}

// Slot 25: D3D12_RESOURCE_ALLOCATION_INFO by value (16 bytes: return buffer in rcx, `this` in
// rdx), then visibleMask, count, descs.
void* device_allocation_info(void* ret, const Object* self, uint32_t visible_mask, uint32_t count,
                             const d3d::ResourceDesc* descs) {
    (void)self;
    return d3d::get_resource_allocation_info(ret, visible_mask, count, descs,
                                             __builtin_return_address(0));
}

// Slot 108: GetResourceAllocationInfo1 (ASSUMED from the call shape; allocation.cpp): slot 25's
// arguments, then D3D12_RESOURCE_ALLOCATION_INFO1* (may be null).
void* device_allocation_info1(void* ret, const Object* self, uint32_t visible_mask, uint32_t count,
                              const d3d::ResourceDesc* descs, void* infos1) {
    (void)self;
    return d3d::get_resource_allocation_info(ret, visible_mask, count, descs,
                                             __builtin_return_address(0), infos1);
}

// Console slot 127: committed resource, CreateCommittedResource3 argument shape (resource.cpp).
HRESULT device_committed_resource(const Object* self, const uint32_t* heap_properties,
                                  uint32_t heap_flags, const d3d::ResourceDesc* desc,
                                  uint32_t initial_state, const void* clear,
                                  const void* protected_session, uint32_t castable_count,
                                  const void* castable_formats, const void* riid, void** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 127, "CreateCommittedResource (console slot 127)", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(desc), heap_flags,
             initial_state);
    return d3d::create_committed_resource(heap_properties, heap_flags, desc, initial_state, clear,
                                          protected_session, castable_count, castable_formats,
                                          riid, out, __builtin_return_address(0));
}

// Slots 20 and 21: (resource, desc, CPU handle by value).
void device_create_rtv(const Object* self, const void* resource, const void* desc, uint64_t dest) {
    (void)self;
    d3d::create_render_target_view(resource, desc, dest, __builtin_return_address(0));
}
void device_create_dsv(const Object* self, const void* resource, const void* desc, uint64_t dest) {
    (void)self;
    d3d::create_depth_stencil_view(resource, desc, dest, __builtin_return_address(0));
}

// Slot 16: CreateRootSignature(nodeMask, blob, size, riid, out) (rootsig.cpp).
HRESULT device_create_root_signature(const Object* self, uint32_t node_mask, const void* blob,
                                     uint64_t size, const void* riid, void** out) {
    (void)self;
    return d3d::create_root_signature(node_mask, blob, size, riid, out,
                                      __builtin_return_address(0));
}

// Console slot 62: compute pipeline (desc, 0, 0, riid, out) (pipeline.cpp).
HRESULT device_compute_pipeline_x(const Object* self, const void* desc, uint64_t arg2,
                                  uint64_t arg3, const void* riid, void** out) {
    (void)self;
    return d3d::create_compute_pipeline_x(desc, arg2, arg3, riid, out,
                                          __builtin_return_address(0));
}

// Slot 39: CreateQueryHeap(desc, riid, out) (query.cpp).
HRESULT device_create_query_heap(const Object* self, const uint32_t* desc, const void* riid,
                                 void** out) {
    (void)self;
    return d3d::create_query_heap(desc, riid, out, __builtin_return_address(0));
}

// Slot 27: the public CreateCommittedResource(heap props, heap flags, desc, state, clear, riid,
// out): the slot 127 path without protected session or castable formats (resource.cpp).
HRESULT device_committed_resource_public(const Object* self, const uint32_t* heap_properties,
                                         uint32_t heap_flags, const d3d::ResourceDesc* desc,
                                         uint32_t initial_state, const void* clear,
                                         const void* riid, void** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 27, "CreateCommittedResource", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(desc), heap_flags, initial_state);
    return d3d::create_committed_resource(heap_properties, heap_flags, desc, initial_state, clear,
                                          nullptr, 0, nullptr, riid, out,
                                          __builtin_return_address(0));
}

// Slot 41: CreateCommandSignature(desc, root signature, riid, out) (command_signature.cpp).
HRESULT device_create_command_signature(const Object* self, const void* desc,
                                        const void* root_signature, const void* riid,
                                        void** out) {
    (void)self;
    return d3d::create_command_signature(desc, root_signature, riid, out,
                                         __builtin_return_address(0));
}

struct MemoryInfo { // MEMORY_BASIC_INFORMATION
    void* base;
    void* allocation_base;
    rt::DWORD allocation_protect;
    uint16_t partition;
    size_t region_size;
    rt::DWORD state, protect, type;
};
extern "C" __declspec(dllimport) size_t VirtualQuery(const void*, MemoryInfo*, size_t);

// True when [address, address + bytes) is committed, readable memory (one region).
bool readable(uint64_t address, uint64_t bytes) {
    MemoryInfo m{};
    if (address < 0x10000 ||
        VirtualQuery(reinterpret_cast<const void*>(address), &m, sizeof m) == 0)
        return false;
    const uint64_t end = reinterpret_cast<uint64_t>(m.base) + m.region_size;
    return m.state == 0x1000 && (m.protect & 0x101) == 0 && m.protect != 0 &&
           address + bytes <= end;
}

// Investigation probe for an unknown (desc, riid, out) creation slot: the first caller dumps
// 0x100 bytes of the desc and every {pointer, size} pair at even qword offsets 1, 3, ... that
// points at readable memory (blobs to D3D12XS_SHADER_DUMP as probe<slot>-<hash>.bin), then
// stops through the slot diagnostic; concurrent callers wait so the dump is complete.
[[maybe_unused]] [[noreturn]] void probe_desc_slot(unsigned slot, const char* kind,
                                                   const void* desc, const void* riid, void** out,
                                                   void* caller) {
    static constinit uint32_t first = 0;
    if (__atomic_exchange_n(&first, 1, __ATOMIC_ACQ_REL) != 0)
        for (;;)
            Sleep(1000);
    Line()
        .str("d3d12_xs.dll: ID3D12Device(x)[")
        .dec(slot)
        .str("] PROBE desc=")
        .hex(reinterpret_cast<uint64_t>(desc))
        .str(" riid=")
        .guid(riid)
        .kv("out", reinterpret_cast<uint64_t>(out))
        .kv("caller", reinterpret_cast<uint64_t>(caller))
        .emit();
    if (desc != nullptr && readable(reinterpret_cast<uint64_t>(desc), 0x100)) {
        dump(kind, desc, 0x100);
        const uint64_t* q = static_cast<const uint64_t*>(desc);
        for (unsigned k = 0; k < 15; ++k) {
            const uint64_t at = q[1 + 2 * k], bytes = q[2 + 2 * k];
            if (bytes == 0 || bytes > (1u << 20) || !readable(at, bytes))
                continue;
            const uint64_t hash = d3d::dump_blob(kind, reinterpret_cast<const void*>(at), bytes);
            Line()
                .str("d3d12_xs.dll: ")
                .str(kind)
                .str(" pair ")
                .dec(k)
                .kv("at", at)
                .kv("bytes", bytes)
                .kv("hash", hash)
                .emit();
        }
        for (unsigned k = 0; k < 32; ++k)
            if (readable(q[k], 0x40) && q[k] >= 0x100000000ull && q[k] < 0x6f0000000000ull)
                Line()
                    .str("d3d12_xs.dll: ")
                    .str(kind)
                    .str(" qword ")
                    .dec(k)
                    .str(" -> readable ")
                    .hex(q[k])
                    .emit();
    }
    rt::stub("d3d12_xs.dll", "ID3D12Device(x) creation slot (probe)", caller, slot,
             reinterpret_cast<uint64_t>(desc), reinterpret_cast<uint64_t>(riid),
             reinterpret_cast<uint64_t>(out));
}

// Console slot 55: final graphics pipeline (base pipeline, count, state block, riid, out)
// (pipeline.cpp).
HRESULT device_final_pipeline(const Object*, const void* base, uint64_t count, const void* state,
                              const void* riid, void** out) {
    return d3d::create_final_pipeline(base, count, state, riid, out, __builtin_return_address(0));
}

// Console slot 57: graphics pipeline from precompiled RDNA2 code (desc, riid, out) (pipeline.cpp).
HRESULT device_isa_graphics_pipeline(const Object*, const void* desc, const void* riid,
                                     void** out) {
    return d3d::create_isa_pipeline(desc, riid, out, __builtin_return_address(0), true);
}

// Console slot 67: compute pipeline from precompiled RDNA2 code (desc, riid, out) (pipeline.cpp).
HRESULT device_isa_pipeline(const Object* self, const void* desc, const void* riid, void** out) {
    (void)self;
    return d3d::create_isa_pipeline(desc, riid, out, __builtin_return_address(0), false);
}

// Console slot 86: pipeline state stream (desc, riid, out) (pipeline.cpp).
HRESULT device_pipeline_from_stream(const Object* self, const void* desc, const void* riid, void** out) {
    (void)self;
    return d3d::create_pipeline_from_stream(desc, riid, out, __builtin_return_address(0));
}

// Console slot 74: register a title memory range (address, page count, out) (resource.cpp).
HRESULT device_register_memory_pool(const Object* self, uint64_t address, uint32_t pages, void* out) {
    (void)self;
    return d3d::register_memory_pool(address, pages, out, __builtin_return_address(0));
}

// Console slot 61: sampler (desc, CPU handle) (views.cpp).
void device_create_sampler_x(const Object* self, const void* desc, uint64_t dest) {
    (void)self;
    d3d::create_sampler_x(desc, dest, __builtin_return_address(0));
}
// Slot 24: CopyDescriptorsSimple(count, dest start, src start, heap type) (views.cpp).
void device_copy_descriptors_simple(const Object* self, uint32_t count, uint64_t dest,
                                    uint64_t src, uint32_t heap_type) {
    (void)self;
    d3d::copy_descriptors_simple(count, dest, src, heap_type, __builtin_return_address(0));
}

HRESULT device_create_fence(const Object* self, uint64_t initial, uint32_t flags, const void* riid,
                            void** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 36, "CreateFence", &calls, __builtin_return_address(0), initial, flags,
             reinterpret_cast<uint64_t>(out));
    return d3d::create_fence(initial, flags, riid, out);
}

} // namespace

namespace d3d {
Object* device() {
    return &g_device;
}

HRESULT object_set_name(Object* self, const wchar_t* name) {
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 32))
        Line()
            .str("d3d12_xs.dll: SetName ")
            .str(self != nullptr && self->magic == rt::com::kObjectMagic ? self->name : "?")
            .kv("object", reinterpret_cast<uint64_t>(self))
            .str(" name=")
            .wstr(name)
            .emit();
    return kOk;
}
} // namespace d3d

namespace {

void setup() {
    if ((reinterpret_cast<uint64_t>(g_device.iid) & 0xff) != 0)
        rt::stub("d3d12_xs.dll", "device layout: byte at +0x18 must be 0 (see kDeviceIid)", __builtin_return_address(0),
                 reinterpret_cast<uint64_t>(g_device.iid), 0, 0, 0);
    init_vtable(g_vt_device);
    g_vt_device[6] = reinterpret_cast<void*>(&d3d::object_set_name);
    g_vt_device[36] = reinterpret_cast<void*>(&device_create_fence);
    d3d::crash_diag_setup();
    d3d::fence_setup();
    g_vt_device[9] = reinterpret_cast<void*>(&device_create_allocator);
    d3d::allocator_setup();
    g_vt_device[73] = reinterpret_cast<void*>(&device_create_list);
    g_vt_device[15] = reinterpret_cast<void*>(&descriptor_increment);
    g_vt_device[133] = reinterpret_cast<void*>(&device_placed_resource_x);
    g_vt_device[14] = reinterpret_cast<void*>(&device_create_heap);
    g_vt_device[18] = reinterpret_cast<void*>(&device_create_srv);
    g_vt_device[19] = reinterpret_cast<void*>(&device_create_uav);
    g_vt_device[20] = reinterpret_cast<void*>(&device_create_rtv);
    g_vt_device[21] = reinterpret_cast<void*>(&device_create_dsv);
    g_vt_device[70] = reinterpret_cast<void*>(&device_create_srv_at_address);
    g_vt_device[71] = reinterpret_cast<void*>(&device_create_uav_at_address);
    g_vt_device[25] = reinterpret_cast<void*>(&device_allocation_info);
    g_vt_device[108] = reinterpret_cast<void*>(&device_allocation_info1);
    g_vt_device[127] = reinterpret_cast<void*>(&device_committed_resource);
    g_vt_device[16] = reinterpret_cast<void*>(&device_create_root_signature);
    g_vt_device[62] = reinterpret_cast<void*>(&device_compute_pipeline_x);
    g_vt_device[39] = reinterpret_cast<void*>(&device_create_query_heap);
    g_vt_device[27] = reinterpret_cast<void*>(&device_committed_resource_public);
    g_vt_device[41] = reinterpret_cast<void*>(&device_create_command_signature);
    g_vt_device[61] = reinterpret_cast<void*>(&device_create_sampler_x);
    g_vt_device[24] = reinterpret_cast<void*>(&device_copy_descriptors_simple);
    g_vt_device[74] = reinterpret_cast<void*>(&device_register_memory_pool);
    g_vt_device[86] = reinterpret_cast<void*>(&device_pipeline_from_stream);
    g_vt_device[67] = reinterpret_cast<void*>(&device_isa_pipeline);
    g_vt_device[57] = reinterpret_cast<void*>(&device_isa_graphics_pipeline);
    g_vt_device[55] = reinterpret_cast<void*>(&device_final_pipeline);
    d3d::heap_setup();
    d3d::resource_setup();
    g_vt_device[78] = reinterpret_cast<void*>(&set_frame_interval);
    g_vt_device[79] = reinterpret_cast<void*>(&schedule_frame_event);
    g_vt_device[80] = reinterpret_cast<void*>(&wait_frame_event);
    g_vt_device[81] = reinterpret_cast<void*>(&frame_statistics);
    d3d::list_setup();
    g_vt_device[8] = reinterpret_cast<void*>(&create_command_queue);
    g_vt_device[48] = reinterpret_cast<void*>(&create_command_queue_x);
    init_vtable(g_vt_queue);
    g_vt_queue[6] = reinterpret_cast<void*>(&d3d::object_set_name);
    g_vt_queue[1] = reinterpret_cast<void*>(&queue_add_ref);
    g_vt_queue[2] = reinterpret_cast<void*>(&queue_release);
    d3d::queue_setup(g_vt_queue);
    g_vt_device[26] = reinterpret_cast<void*>(&get_custom_heap_properties);
}

} // namespace

extern "C" {

rt::BOOL __stdcall _DllMainCRTStartup(void*, DWORD reason, void*) {
    if (reason == 1) // DLL_PROCESS_ATTACH
        setup();
    else if (reason == 0) // DLL_PROCESS_DETACH
        d3d::stats::print_summary();
    return 1;
}

HRESULT D3D12ConfigureVirtualMemoryX(const void* config) {
    Line()
        .str("d3d12_xs.dll: D3D12ConfigureVirtualMemoryX")
        .kv("config", reinterpret_cast<uint64_t>(config))
        .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
        .str(" -> S_OK (ASSUMED: fields not interpreted)")
        .emit();
    if (config != nullptr)
        dump("virtual memory config", config, 32);
    return kOk;
}

HRESULT D3D12XboxCreateDevice(void* adapter, const void* params, const void* riid, void** out) {
    void* caller = __builtin_return_address(0);
    Line l;
    l.str("d3d12_xs.dll: D3D12XboxCreateDevice").kv("adapter", reinterpret_cast<uint64_t>(adapter));
    l.str(" riid=").guid(riid).kv("caller", reinterpret_cast<uint64_t>(caller));
    if (params != nullptr)
        l.kv("params", reinterpret_cast<uint64_t>(params));
    l.emit();
    if (params != nullptr)
        dump("create-device params", params, 0x60);
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kDeviceIid)) {
        Line().str("d3d12_xs.dll: unknown device interface, stopping").emit();
        rt::stub("d3d12_xs.dll", "D3D12XboxCreateDevice", caller,
                 reinterpret_cast<uint64_t>(adapter), reinterpret_cast<uint64_t>(params),
                 reinterpret_cast<uint64_t>(riid), reinterpret_cast<uint64_t>(out));
    }
    rt::start_hang_dump(); // RT_HANG_DUMP_SECONDS (diagnostics)
    if (!vkb::init()) {
        Line()
            .str("d3d12_xs.dll: D3D12XboxCreateDevice -> E_FAIL (Vulkan backend unavailable)")
            .emit();
        return kFail;
    }
    *out = &g_device;
    return kOk;
}

} // extern "C"

// D3D12SerializeVersionedRootSignature(desc, blob, error blob): rootsig.cpp.
extern "C" HRESULT D3D12SerializeVersionedRootSignature(const void* desc, void** blob,
                                                         void** error) {
    return d3d::serialize_versioned_root_signature(desc, blob, error,
                                                   __builtin_return_address(0));
}
