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
//   D3D12SerializeVersionedRootSignature   diagnostic stub (not reached yet).
//
// Device methods (slot = index in the vtable; the order matches the public ID3D12Device as far
// as the title's arguments show):
//   26 GetCustomHeapProperties(nodeMask, D3D12_HEAP_TYPE) -> D3D12_HEAP_PROPERTIES by value.
//      Observed convention: the return buffer comes in rcx and `this` in rdx. Values follow
//      D3D12's documented mapping for a UMA adapter without cache coherence, the console profile
//      this layer emulates (hypothesis): DEFAULT -> NOT_AVAILABLE/L0, UPLOAD -> WRITE_COMBINE/L0,
//      READBACK -> WRITE_BACK/L0, type CUSTOM, node masks = nodeMask. Other heap types:
//      E_INVALIDARG is not possible (no HRESULT), so they stop with a diagnostic.

#include <stdint.h>

#include <rt/com.hpp>
#include <rt/diag.hpp>
#include <rt/guid.hpp>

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

constexpr rt::Guid kDeviceIid = rt::guid("5405c344-d457-444e-b4dd-2366e45aee39");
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
} // namespace d3d

namespace {

void setup() {
    init_vtable(g_vt_device);
    g_vt_device[36] = reinterpret_cast<void*>(&device_create_fence);
    d3d::fence_setup();
    g_vt_device[9] = reinterpret_cast<void*>(&device_create_allocator);
    d3d::allocator_setup();
    g_vt_device[73] = reinterpret_cast<void*>(&device_create_list);
    g_vt_device[15] = reinterpret_cast<void*>(&descriptor_increment);
    g_vt_device[133] = reinterpret_cast<void*>(&device_placed_resource_x);
    g_vt_device[14] = reinterpret_cast<void*>(&device_create_heap);
    d3d::heap_setup();
    d3d::resource_setup();
    g_vt_device[78] = reinterpret_cast<void*>(&set_frame_interval);
    g_vt_device[79] = reinterpret_cast<void*>(&schedule_frame_event);
    d3d::list_setup();
    g_vt_device[8] = reinterpret_cast<void*>(&create_command_queue);
    g_vt_device[48] = reinterpret_cast<void*>(&create_command_queue_x);
    init_vtable(g_vt_queue);
    g_vt_queue[1] = reinterpret_cast<void*>(&queue_add_ref);
    g_vt_queue[2] = reinterpret_cast<void*>(&queue_release);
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

RT_STUB("d3d12_xs.dll", D3D12SerializeVersionedRootSignature)
