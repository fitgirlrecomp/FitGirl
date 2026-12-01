// ID3D12Resource for resources placed at an address the title owns (console slot 133).
//
// On the console CPU and GPU share memory, so the title allocates memory itself (xmem physical
// pages mapped at a virtual address), then creates a resource at that address. The resource is
// that memory: its GPU virtual address is the address, and Map returns it.
//
// GPU backing (ADR-0002, E3b): on first GPU use a buffer resource imports its title memory with
// VK_EXT_external_memory_host (the range rounded out to the import alignment), so the GPU reads
// and writes the title's memory with no copy. E3b measured about 6 GiB/s and an import cost of
// about 100 ms per GiB for this path: correct, but slow for resources the GPU reads often;
// promoting those to device-local copies is future work. Textures are not backed yet.
// Recording/submission owners retain buffers and their shared backing allocations. Compute
// submissions conservatively retain all imported allocations for indirect guest addresses.
//
// Slots (public ID3D12Resource; IUnknown 0-2, ID3D12Object 3-6, ID3D12DeviceChild 7):
//    7 GetDevice   8 Map(subresource, readRange, void** data) -> the address (+ nothing: the
//    whole resource is mapped)   9 Unmap: nothing to do   10 GetDesc -> D3D12_RESOURCE_DESC by
//    value (return buffer in rcx, `this` in rdx, the convention the title uses)
//   11 GetGPUVirtualAddress -> the address
#include <rt/diag.hpp>
#include <rt/guid.hpp>
#include <rt/page_alias.hpp>
#include <rt/va_table.hpp>

#include <rt/rdna_draw_rules.hpp>
#include "objects.hpp"
#include "../include/xruntime_memory.h"
#include "recording.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
__declspec(dllimport) void* VirtualAlloc(void*, size_t, rt::DWORD, rt::DWORD);
__declspec(dllimport) rt::BOOL QueryPerformanceCounter(int64_t*);
__declspec(dllimport) rt::DWORD GetCurrentThreadId();
__declspec(dllimport) rt::BOOL QueryPerformanceFrequency(int64_t*);
struct MemoryInfo { // MEMORY_BASIC_INFORMATION
    void* base;
    void* allocation_base;
    rt::DWORD allocation_protect;
    uint16_t partition;
    size_t region_size;
    rt::DWORD state, protect, type;
};
__declspec(dllimport) size_t VirtualQuery(const void*, MemoryInfo*, size_t);
__declspec(dllimport) rt::BOOL VirtualFree(void*, size_t, rt::DWORD);
__declspec(dllimport) void* GetModuleHandleW(const wchar_t*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
}

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

constexpr rt::Guid kResourceIid = rt::guid("696442be-a72e-4059-bc79-5b5c98040fad");

constinit void* g_vt_resource[kSlots] = {};

struct Allocation;
struct Resource {
    Object header;
    ResourceDesc desc;
    uint64_t address;
    uint32_t initial_state;
    uint32_t refs;
    VkBuffer vk_buffer; // null until first GPU use
    uint64_t vk_offset; // offset of `address` inside the imported range
    bool owned;         // committed resource: the memory at `address` is this layer's
    bool title_heap;    // ... and came from the title's XMem allocation hook
    Allocation* allocation;
    // Device image backing of a texture (images section below); null until first requested.
    VkImage vk_image;
    VkDeviceMemory vk_image_memory;
    VkFormat vk_format;
    uint8_t image_state; // 0 not tried, 1 ready, 2 unsupported
};

struct OwnedBlock {
    OwnedBlock* next;
    uint64_t address;
    bool title_heap;
};
struct BorrowedOwner {
    BorrowedOwner* next;
    Object* identity;
};
struct Allocation {
    Object header;
    uint32_t refs;
    Allocation* next;
    uint64_t start, bytes, device;
    VkBuffer buffer;
    VkDeviceMemory memory;
    bool in_table;
    OwnedBlock* owners;
    BorrowedOwner* borrowers;
};
constinit void* g_vt_allocation[kSlots] = {};
constinit Allocation* g_allocations = nullptr;

// ---- Guest GPU virtual addresses (rt/va_table.hpp) ----------------------------------------
//
// A backing Allocation owns one imported buffer for a committed guest interval. Placed
// resource aliases share that backing, device address and table entries. The table is mapped
// once per Allocation and unmapped only after its last resource/recording reference retires.
// Compute recordings retain every imported allocation visible when Dispatch is recorded,
// covering valid indirect guest pointers as well as explicit root descriptors. Callers must
// keep borrowed VirtualAlloc/XMem mappings accessible and synchronize CPU writes with GPU use.
// Shader table storage remains the shared ABI: 40-bit guest VA, 64 KiB pages, SpecId 100.
constexpr uint64_t kVaPage = rt::VaTable::kPage;
constexpr uint32_t kVaL2Pages = 256;
constinit rt::VaTable g_va{};
constinit bool g_va_ready = false;
constinit uint64_t g_va_device = 0;

constexpr uint32_t kMaxLive = 8192;
constinit Resource* g_live[kMaxLive] = {};

// The title's XMem allocation hooks. On the console, system components such as D3D allocate
// memory through XMemAlloc, which calls the title's replacement when the title exports
// __XMemAllocationHooks__ (this title does: {alloc, free, ...} at exe+0x146844380, alloc =
// (size, attributes) -> pointer, free = (pointer, attributes)). The title relies on it: it
// sub-allocates its full-screen render targets from a budget it registers for allocator id 128
// around their creation (exe+0x14247ad10, exe+0x145c8f990), and asserts the budget was used.
// Attributes: allocator id in bits 16..23 (the hook dispatches on them, exe+0x144deb467) and
// 0b10 in bits 14..15 (the budget callback serves only those, exe+0x1456a2a66). The real D3D
// runtime's full attribute value is unknown; kCommittedAttributes is the smallest value those
// two checks accept (ASSUMED).
struct XMemHooks {
    void* (*alloc)(size_t size, uint64_t attributes);
    void (*free)(void* address, uint64_t attributes);
};
constexpr uint64_t kCommittedAttributes = (uint64_t{128} << 16) | 0x8000;

const XMemHooks* title_hooks() {
    static constinit const XMemHooks* hooks = nullptr;
    static constinit bool looked = false;
    static constinit void* lock = nullptr;
    AcquireSRWLockExclusive(&lock);
    if (!looked) {
        hooks = static_cast<const XMemHooks*>(
            GetProcAddress(GetModuleHandleW(nullptr), "__XMemAllocationHooks__"));
        looked = true;
        Line()
            .str("d3d12_xs.dll: title XMem allocation hooks ")
            .str(hooks != nullptr && hooks->alloc != nullptr ? "found" : "absent (VirtualAlloc)")
            .kv("at", reinterpret_cast<uint64_t>(hooks))
            .emit();
    }
    const XMemHooks* result =
        hooks != nullptr && hooks->alloc != nullptr && hooks->free != nullptr ? hooks : nullptr;
    ReleaseSRWLockExclusive(&lock);
    return result;
}
constinit void* g_import_lock = nullptr;
// Owner of g_import_lock (thread id, 0 = free), for the hang dump (crash_diag.cpp).
constinit volatile uint32_t g_import_owner = 0;
// Diagnostic: the step a placed-resource creation is in (null when none; last thread), for the
// hang dump. Several threads may create resources: this shows the latest one only.
constinit const char* volatile g_create_stage = nullptr;
constinit volatile uint32_t g_create_thread = 0;
inline void import_lock() {
    AcquireSRWLockExclusive(&g_import_lock);
    g_import_owner = GetCurrentThreadId();
}
inline void import_unlock() {
    g_import_owner = 0;
    ReleaseSRWLockExclusive(&g_import_lock);
}

uint32_t find_type(uint32_t bits) {
    const auto& m = vkb::get().memory;
    for (uint32_t i = 0; i < m.memoryTypeCount; ++i)
        if ((bits & (1u << i)) &&
            (m.memoryTypes[i].propertyFlags &
             (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
            return i;
    return ~0u;
}

// Imports the resource's title memory. Caller holds g_import_lock.
// Creates the table storage once. Caller holds g_import_lock.
//
// Storage: a plain host-visible coherent allocation with a device address, device-local when
// such a type exists (GPU lookups then stay in VRAM; type 4 on the target host), else cached
// host memory. Earlier plain allocations of these types failed with OUT_OF_DEVICE_MEMORY; they
// stopped failing once imports over uncommitted memory were avoided (range_committed), which
// poisoned the process's later allocations.
bool va_ready() {
    if (g_va_ready)
        return true;
    const auto& b = vkb::get();
    if (!b.buffer_device_address)
        return false;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = rt::VaTable::storage_bytes(kVaL2Pages);
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* host = nullptr;
    VkResult vr = b.create_buffer(b.device, &bci, nullptr, &buffer);
    uint32_t type = ~0u;
    if (vr == VK_SUCCESS) {
        VkMemoryRequirements req{};
        b.buffer_memory_requirements(b.device, buffer, &req);
        const auto& m = b.memory;
        // Device-local + host-visible first (GPU lookups stay in VRAM), else cached host memory.
        const VkMemoryPropertyFlags hv =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        const VkMemoryPropertyFlags wants[2] = {hv | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                                hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT};
        for (uint32_t w = 0; w < 2 && type == ~0u; ++w)
            for (uint32_t i = 0; i < m.memoryTypeCount && type == ~0u; ++i)
                if ((req.memoryTypeBits & (1u << i)) &&
                    (m.memoryTypes[i].propertyFlags & wants[w]) == wants[w])
                    type = i;
        VkMemoryAllocateFlagsInfo flags{};
        flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.pNext = &flags;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        vr = type == ~0u ? VK_ERROR_FORMAT_NOT_SUPPORTED
                         : b.allocate_memory(b.device, &mai, nullptr, &memory);
        if (vr == VK_SUCCESS)
            vr = b.bind_buffer_memory(b.device, buffer, memory, 0);
        if (vr == VK_SUCCESS)
            vr = b.map_memory(b.device, memory, 0, VK_WHOLE_SIZE, 0, &host);
    }
    if (vr != VK_SUCCESS) {
        Line()
            .str("d3d12_xs.dll: VA table storage could not be created")
            .kv("VkResult", static_cast<uint32_t>(vr))
            .kv("type", type)
            .emit();
        if (memory != VK_NULL_HANDLE)
            b.free_memory(b.device, memory, nullptr);
        if (buffer != VK_NULL_HANDLE)
            b.destroy_buffer(b.device, buffer, nullptr);
        return false;
    }
    VkBufferDeviceAddressInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    ai.buffer = buffer;
    g_va_device = b.buffer_device_address_of(b.device, &ai);
    g_va.init(host, g_va_device, kVaL2Pages);
    g_va_ready = true;
    Line()
        .str("d3d12_xs.dll: VA table")
        .kv("device", g_va_device)
        .kv("bytes", bci.size)
        .kv("type", type)
        .emit();
    return true;
}

void live_add(Resource* r) {
    for (auto& s : g_live)
        if (s == nullptr) {
            s = r;
            return;
        }
    Line().str("d3d12_xs.dll: more than 8192 live resources: not tracked for VA lookup").emit();
}
bool live_contains(const void* p) {
    for (Resource* s : g_live)
        if (s != nullptr && s == p)
            return true;
    return false;
}
void live_remove(Resource* r) {
    for (auto& s : g_live)
        if (s == r)
            s = nullptr;
}

bool import_range(Resource* r, uint64_t align);

// Imports whole 64 KiB pages around the resource (the VA table's granularity). When that range
// cannot be imported (it may reach memory of another kind, e.g. a resource placed in a static
// array of an image), the host import alignment is used instead: the import then serves root
// descriptors and copies but is not in the VA table (raw shader addresses cannot reach it; logged).
bool import_backing(Resource* r) {
    const auto& b = vkb::get();
    if (!b.external_memory_host || r->desc.dimension != 1 || r->desc.width == 0)
        return false;
    const uint64_t host_align = b.host_pointer_alignment == 0 ? 4096 : b.host_pointer_alignment;
    if (import_range(r, host_align > kVaPage ? host_align : kVaPage))
        return true;
    return host_align < kVaPage && import_range(r, host_align);
}

// True when every page of [start, end) is committed and accessible. Measured (Proton 10, NVIDIA
// 595, scratchpad probe 2026-11-28): one host-pointer import over a range that reaches reserved
// but uncommitted pages fails with VK_ERROR_OUT_OF_DEVICE_MEMORY and every later import in the
// process fails the same way, while an import failing over committed image pages does not have
// that effect. Such ranges are therefore never handed to the driver.
bool range_committed(uint64_t start, uint64_t end) {
    void* allocation_base = nullptr;
    for (uint64_t at = start; at < end;) {
        MemoryInfo info{};
        if (VirtualQuery(reinterpret_cast<const void*>(at), &info, sizeof info) == 0)
            return false;
        if (!allocation_base)
            allocation_base = info.allocation_base;
        if (info.allocation_base != allocation_base)
            return false;
        constexpr uint32_t kCommit = 0x1000, kNoAccess = 0x01, kGuard = 0x100;
        if (info.state != kCommit || (info.protect & (kNoAccess | kGuard)) != 0 ||
            ((info.protect & 0xff) != 0x04 && (info.protect & 0xff) != 0x40))
            return false;
        const uint64_t next = reinterpret_cast<uint64_t>(info.base) + info.region_size;
        if (next <= at)
            return false;
        at = next;
    }
    return true;
}

bool allocation_extent(uint64_t address, uint64_t* start, uint64_t* end) {
    MemoryInfo first{};
    if (!VirtualQuery(reinterpret_cast<void*>(address), &first, sizeof first) ||
        first.type != 0x20000 /* MEM_PRIVATE */)
        return false;
    const uint64_t base = reinterpret_cast<uint64_t>(first.allocation_base);
    uint64_t at = base;
    for (;;) {
        MemoryInfo info{};
        if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info))
            return false;
        if (info.allocation_base != first.allocation_base)
            break;
        const uint64_t next = reinterpret_cast<uint64_t>(info.base) + info.region_size;
        if (next <= at || !range_committed(at, next))
            return false;
        at = next;
    }
    *start = base;
    *end = at;
    return at > base;
}

bool add_owner(Allocation* a, const Resource* r) {
    if (!r->owned)
        return true;
    for (auto* block = a->owners; block; block = block->next)
        if (block->address == r->address)
            return true;
    auto* block = static_cast<OwnedBlock*>(HeapAlloc(GetProcessHeap(), 0, sizeof(OwnedBlock)));
    if (!block)
        return false;
    *block = {a->owners, r->address, r->title_heap};
    a->owners = block;
    return true;
}

void attach(Resource* r, Allocation* a) {
    r->allocation = a;
    r->vk_buffer = a->buffer;
    r->vk_offset = r->address - a->start;
}

bool import_range(Resource* r, uint64_t align) {
    const auto& b = vkb::get();
    if (!r->desc.width || r->address > UINT64_MAX - r->desc.width ||
        r->address + r->desc.width > UINT64_MAX - (align - 1))
        return false;
    uint64_t start = r->address & ~(align - 1);
    uint64_t end = (r->address + r->desc.width + align - 1) & ~(align - 1);
    uint64_t allocation_start = 0, allocation_end = 0;
    if (allocation_extent(r->address, &allocation_start, &allocation_end) &&
        (allocation_start & (align - 1)) == 0 && (allocation_end & (align - 1)) == 0 &&
        allocation_end >= end) {
        start = allocation_start;
        end = allocation_end;
    }
    for (Allocation* a = g_allocations; a; a = a->next) {
        if (r->address >= a->start && r->desc.width <= a->bytes &&
            r->address - a->start <= a->bytes - r->desc.width) {
            if (!add_owner(a, r))
                return false;
            __atomic_add_fetch(&a->refs, 1, __ATOMIC_RELAXED);
            attach(r, a);
            return true;
        }
        // A partially covered range would create competing device addresses for guest pages.
        if (start < a->start + a->bytes && a->start < end) {
            Line().str("d3d12_xs.dll: allocation import refused: partial overlap with live backing")
                .kv("start", start).kv("bytes", end - start).emit();
            return false;
        }
    }
    if (!range_committed(start, end))
        return false;
    void* host = reinterpret_cast<void*>(start);
    VkMemoryHostPointerPropertiesEXT hp{};
    hp.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
    VkResult vr = b.host_pointer_properties(
        b.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, host, &hp);
    if (vr != VK_SUCCESS) {
        Line()
            .str("d3d12_xs.dll: host pointer properties")
            .kv("VkResult", static_cast<uint32_t>(vr))
            .kv("at", start)
            .emit();
        return false;
    }
    VkExternalMemoryBufferCreateInfo ext{};
    ext.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.pNext = &ext;
    bci.size = end - start;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                (b.buffer_device_address ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0);
    VkBuffer buffer = VK_NULL_HANDLE;
    if (b.create_buffer(b.device, &bci, nullptr, &buffer) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req{};
    b.buffer_memory_requirements(b.device, buffer, &req);
    if (req.size > end - start) {
        b.destroy_buffer(b.device, buffer, nullptr);
        return false;
    }
    const uint32_t type = find_type(req.memoryTypeBits & hp.memoryTypeBits);
    VkMemoryAllocateFlagsInfo flags{};
    flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkImportMemoryHostPointerInfoEXT imp{};
    imp.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
    imp.pNext = b.buffer_device_address ? &flags : nullptr;
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    imp.pHostPointer = host;
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &imp;
    mai.allocationSize = end - start;
    mai.memoryTypeIndex = type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    vr = type == ~0u ? VK_ERROR_FORMAT_NOT_SUPPORTED
                     : b.allocate_memory(b.device, &mai, nullptr, &memory);
    if (vr != VK_SUCCESS || b.bind_buffer_memory(b.device, buffer, memory, 0) != VK_SUCCESS) {
        Line()
            .str("d3d12_xs.dll: importing resource memory failed")
            .kv("VkResult", static_cast<uint32_t>(vr))
            .kv("at", start)
            .kv("bytes", end - start)
            .emit();
        if (memory != VK_NULL_HANDLE)
            b.free_memory(b.device, memory, nullptr);
        b.destroy_buffer(b.device, buffer, nullptr);
        return false;
    }
    auto* allocation = static_cast<Allocation*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Allocation)));
    if (!allocation) {
        b.destroy_buffer(b.device, buffer, nullptr);
        b.free_memory(b.device, memory, nullptr);
        return false;
    }
    VkBufferDeviceAddressInfo address_info{};
    address_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    address_info.buffer = buffer;
    const uint64_t device =
        b.buffer_device_address ? b.buffer_device_address_of(b.device, &address_info) : 0;
    *allocation = {{g_vt_allocation, "d3d12_xs.dll", "GPU-allocation", &rt::kIUnknown},
                   1,
                   nullptr,
                   start,
                   end - start,
                   device,
                   buffer,
                   memory,
                   false,
                   nullptr,
                   nullptr};
    if (!add_owner(allocation, r)) {
        b.destroy_buffer(b.device, buffer, nullptr);
        b.free_memory(b.device, memory, nullptr);
        HeapFree(GetProcessHeap(), 0, allocation);
        return false;
    }
    const bool in_table = device && va_ready() && ((start | end) & (kVaPage - 1)) == 0 &&
                          g_va.map(start, end - start, device);
    allocation->in_table = in_table;
    allocation->next = g_allocations;
    g_allocations = allocation;
    attach(r, allocation);
    static constinit uint64_t imports = 0;
    if (rt::should_log(rt::bump(&imports), 32) || !in_table)
        Line()
            .str("d3d12_xs.dll: resource memory imported")
            .kv("at", start)
            .kv("bytes", end - start)
            .kv("type", type)
            .kv("device", allocation->device)
            .str(in_table ? "" : " (NOT in the VA table)")
            .emit();
    return true;
}

uint32_t allocation_add_ref(Allocation* a) {
    return __atomic_add_fetch(&a->refs, 1, __ATOMIC_RELAXED);
}
uint32_t allocation_release(Allocation* a) {
    // The registry is weak. Remove its last reference under the same lock as VA lookup,
    // so lookup cannot resurrect an allocation that has already reached zero references.
    import_lock();
    const uint32_t left = __atomic_sub_fetch(&a->refs, 1, __ATOMIC_ACQ_REL);
    if (!left) {
        Allocation** link = &g_allocations;
        while (*link && *link != a)
            link = &(*link)->next;
        if (*link)
            *link = a->next;
        if (a->in_table)
            g_va.unmap_if(a->start, a->bytes, a->device);
    }
    import_unlock();
    if (!left) {
        const auto& b = vkb::get();
        b.destroy_buffer(b.device, a->buffer, nullptr);
        b.free_memory(b.device, a->memory, nullptr);
        while (a->owners) {
            OwnedBlock* block = a->owners;
            a->owners = block->next;
            if (block->title_heap)
                title_hooks()->free(reinterpret_cast<void*>(block->address), kCommittedAttributes);
            else
                VirtualFree(reinterpret_cast<void*>(block->address), 0, 0x8000);
            HeapFree(GetProcessHeap(), 0, block);
        }
        while (a->borrowers) {
            BorrowedOwner* node = a->borrowers;
            a->borrowers = node->next;
            using Release = uint32_t (*)(Object*);
            reinterpret_cast<Release>(node->identity->vtable[2])(node->identity);
            HeapFree(GetProcessHeap(), 0, node);
        }
        HeapFree(GetProcessHeap(), 0, a);
    }
    return left;
}

uint32_t resource_add_ref(Resource* r) {
    return __atomic_add_fetch(&r->refs, 1, __ATOMIC_RELAXED);
}

// D3D12XS_RESOURCE_POOL=1 (diagnostic): each resource object gets its own committed pages
// (VirtualAlloc) instead of a process-heap block, so a write through a stale pointer into the
// process heap cannot land in one, and a write that follows the object shows it is aimed at it.
bool resource_pool() {
    static constinit int state = 0;
    if (state == 0) {
        char v[4] = {};
        state = GetEnvironmentVariableA("D3D12XS_RESOURCE_POOL", v, sizeof v) == 1 && v[0] == '1' ? 2 : 1;
        if (state == 2)
            Line().str("d3d12_xs.dll: resource objects in their own pages (D3D12XS_RESOURCE_POOL)").emit();
    }
    return state == 2;
}
void* resource_object_alloc(size_t bytes) {
    return resource_pool() ? VirtualAlloc(nullptr, bytes, 0x3000, 0x04)
                           : HeapAlloc(GetProcessHeap(), 0, bytes);
}
void resource_object_free(void* p) {
    if (resource_pool())
        VirtualFree(p, 0, 0x8000);
    else
        HeapFree(GetProcessHeap(), 0, p);
}

// D3D12XS_RESOURCE_TOMBSTONES=1 (diagnostic): a released resource's memory is not freed; its
// vtable becomes one whose every slot (AddRef and Release too) is a diagnostic stop, so a use
// after release stops with the object and slot instead of running whatever reused the memory.
// It leaks every released resource object (its GPU memory is still released).
constinit void* g_vt_dead_resource[kSlots] = {};
bool tombstones() {
    static constinit int state = 0; // 0 unread, 1 off, 2 on
    if (state == 0) {
        char v[4] = {};
        state = GetEnvironmentVariableA("D3D12XS_RESOURCE_TOMBSTONES", v, sizeof v) == 1 && v[0] == '1' ? 2 : 1;
        if (state == 2) {
            init_vtable(g_vt_dead_resource, "ID3D12Resource (RELEASED: use after release)");
            for (unsigned i = 0; i < 3; ++i)
                g_vt_dead_resource[i] = rt::com::diagnostic_slot(i);
            Line().str("d3d12_xs.dll: resource tombstones ON (released resources are kept, poisoned)").emit();
        }
    }
    return state == 2;
}

uint32_t resource_release(Resource* r) {
    const uint32_t left = __atomic_sub_fetch(&r->refs, 1, __ATOMIC_ACQ_REL);
    if (left > 0x7fffffffu)
        rt::stub("d3d12_xs.dll", "ID3D12Resource::Release below zero", __builtin_return_address(0),
                 reinterpret_cast<uint64_t>(r), left, 0, 0);
    if (left == 0) {
        import_lock();
        live_remove(r);
        import_unlock();
        if (r->vk_image != VK_NULL_HANDLE) {
            // ASSUMPTION: the title does not release a render target while the GPU still uses
            // it (D3D12 requires the same); deferred destruction of images is not implemented
            // (buffers go through the allocation retirement below).
            const auto& b = vkb::get();
            b.destroy_image(b.device, r->vk_image, nullptr);
            b.free_memory(b.device, r->vk_image_memory, nullptr);
        }
        if (r->allocation)
            allocation_release(r->allocation);
        else if (r->owned && r->title_heap)
            title_hooks()->free(reinterpret_cast<void*>(r->address), kCommittedAttributes);
        else if (r->owned)
            VirtualFree(reinterpret_cast<void*>(r->address), 0, 0x8000);
        if (tombstones()) {
            static constinit uint64_t kept = 0;
            const uint64_t n = rt::bump(&kept);
            if (rt::should_log(n, 64))
                Line().str("d3d12_xs.dll: resource released (tombstone) #").dec(n)
                    .kv("resource", reinterpret_cast<uint64_t>(r))
                    .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0))).emit();
            r->header.vtable = g_vt_dead_resource;
        } else {
            resource_object_free(r);
        }
    }
    return left;
}

HRESULT resource_get_device(Resource*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

HRESULT resource_map(Resource* r, uint32_t subresource, const void* read_range, void** data) {
    static constinit uint64_t calls = 0;
    log_call(&r->header, 8, "Map -> the title's address", &calls, __builtin_return_address(0),
             subresource, reinterpret_cast<uint64_t>(read_range), r->address);
    if (data != nullptr)
        *data = reinterpret_cast<void*>(r->address);
    return kOk;
}

void resource_unmap(Resource*, uint32_t, const void*) {}

// Slot 10, GetDesc: D3D12_RESOURCE_DESC by value. The title's call (exe+0x14501f7fc, boot s13)
// passes the resource in rcx and its return buffer in rdx (the member-function order; the
// device's by-value methods are called the other way round, see d3d12_xs.cpp). This function
// had them swapped: it copied the title's uninitialised buffer over the resource object (the
// vtable included), and the title's next call through that resource jumped into stack data.
ResourceDesc* resource_get_desc(Resource* r, ResourceDesc* ret) {
    if (r == nullptr || r->header.vtable != g_vt_resource) {
        const auto* other = reinterpret_cast<const Resource*>(ret);
        rt::stub("d3d12_xs.dll",
                 other != nullptr && other->header.vtable == g_vt_resource
                     ? "ID3D12Resource::GetDesc (arguments in the other order)"
                     : "ID3D12Resource::GetDesc (not a resource)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(r),
                 reinterpret_cast<uint64_t>(ret), 0, 0);
    }
    *ret = r->desc;
    return ret;
}

uint64_t resource_gpu_address(Resource* r) {
    return r->address;
}

} // namespace

extern "C" int32_t XRuntimeGetBufferAllocation(void* resource, XrmAllocationInfo* info) {
    if (!info || info->size != sizeof(*info)) return kInvalidArg;
    *info = {sizeof(*info), 0, 0, 0, 0};
    VkBuffer buffer{};
    uint64_t offset = 0;
    if (!resource_vk_buffer(resource, &buffer, &offset))
        return kInvalidArg;
    auto* r = static_cast<Resource*>(resource);
    import_lock();
    const Allocation* a = r->allocation;
    *info = {sizeof(*info),
             (a->owners ? 1u : 0u) | (a->borrowers ? 2u : 0u) | (a->in_table ? 4u : 0u), a->start,
             a->bytes, a->device};
    import_unlock();
    return kOk;
}
extern "C" int32_t XRuntimeAttachAllocationOwner(void* resource, void* owner) {
    auto* source = static_cast<Object*>(owner);
    if (!source || !source->vtable || !source->vtable[0] || owner == resource)
        return kInvalidArg;
    // Never permit our resource/allocation to own itself indirectly through another alias.
    if (source->vtable == g_vt_resource || source->vtable == g_vt_allocation)
        return kInvalidArg;
    VkBuffer buffer{};
    uint64_t offset = 0;
    if (!resource_vk_buffer(resource, &buffer, &offset))
        return kInvalidArg;
    auto* node = static_cast<BorrowedOwner*>(HeapAlloc(GetProcessHeap(), 0, sizeof(BorrowedOwner)));
    if (!node)
        return kOutOfMemory;
    Object* identity = nullptr;
    using Query = HRESULT (*)(Object*, const void*, void**);
    const HRESULT hr = reinterpret_cast<Query>(source->vtable[0])(
        source, &rt::kIUnknown, reinterpret_cast<void**>(&identity));
    if (hr != kOk || !identity) {
        HeapFree(GetProcessHeap(), 0, node);
        return kInvalidArg;
    }
    bool attached = false;
    HRESULT result = kInvalidArg;
    if (identity->vtable != g_vt_resource && identity->vtable != g_vt_allocation) {
        import_lock();
        auto* a = static_cast<Resource*>(resource)->allocation;
        if (!a->owners) {
            bool duplicate = false;
            for (auto* n = a->borrowers; n; n = n->next)
                duplicate |= n->identity == identity;
            if (!duplicate) {
                *node = {a->borrowers, identity};
                a->borrowers = node;
                attached = true;
            }
            result = kOk;
        }
        import_unlock();
    }
    // Foreign QueryInterface/Release can reenter this runtime. Neither runs under the lock.
    if (!attached) {
        using Release = uint32_t (*)(Object*);
        reinterpret_cast<Release>(identity->vtable[2])(identity);
        HeapFree(GetProcessHeap(), 0, node);
    }
    return result;
}

bool resource_vk_buffer(void* resource, VkBuffer* buffer, uint64_t* offset) {
    auto* r = static_cast<Resource*>(resource);
    if (r == nullptr || r->header.magic != rt::com::kObjectMagic ||
        r->header.vtable != g_vt_resource)
        return false;
    import_lock();
    const bool ok = r->vk_buffer != VK_NULL_HANDLE || import_backing(r);
    import_unlock();
    if (!ok)
        return false;
    *buffer = r->vk_buffer;
    *offset = r->vk_offset;
    return true;
}

bool va_to_device_direct(uint64_t va, uint64_t bytes, uint64_t* device, Recording* ownership) {
    if (!bytes || va > UINT64_MAX - bytes)
        return false;
    import_lock();
    bool ok = false;
    for (Allocation* a = g_allocations; a; a = a->next)
        if (a->device && va >= a->start && bytes <= a->bytes && va - a->start <= a->bytes - bytes) {
            ok = !ownership || recording_hold(ownership, a);
            if (ok)
                *device = a->device + (va - a->start);
            break;
        }
    import_unlock();
    return ok;
}

bool va_to_buffer_direct(uint64_t va, uint64_t bytes, VkBuffer* buffer, uint64_t* offset,
                         Recording* ownership) {
    if (!bytes || va > UINT64_MAX - bytes)
        return false;
    import_lock();
    bool ok = false;
    for (Allocation* a = g_allocations; a; a = a->next)
        if (va >= a->start && bytes <= a->bytes && va - a->start <= a->bytes - bytes) {
            ok = !ownership || recording_hold(ownership, a);
            if (ok) {
                *buffer = a->buffer;
                *offset = va - a->start;
            }
            break;
        }
    import_unlock();
    return ok;
}

// The allocation that holds [va, va + bytes) for the GPU. A GPU page mapping (queue slot 31,
// gpu_alias_resolve) is what the GPU sees at its range, so when one covers the range the
// allocation holding its CPU alias is the answer, whatever CPU pages the address also has: the
// title's video planes (Bink, boot c15) have zero-filled committed CPU pages at their GPU VAs,
// an import of which was found first and the GPU sampled zeros while the decoded frames were in
// the pool pages behind the mapping. Without a mapping: the address's own pages.
bool va_to_device(uint64_t va, uint64_t bytes, uint64_t* device, Recording* ownership) {
    uint64_t cpu = 0;
    if (gpu_alias_resolve(va, bytes, &cpu))
        return va_to_device_direct(cpu, bytes, device, ownership);
    return va_to_device_direct(va, bytes, device, ownership);
}

bool va_to_buffer(uint64_t va, uint64_t bytes, VkBuffer* buffer, uint64_t* offset,
                  Recording* ownership) {
    uint64_t cpu = 0;
    if (gpu_alias_resolve(va, bytes, &cpu))
        return va_to_buffer_direct(cpu, bytes, buffer, offset, ownership);
    return va_to_buffer_direct(va, bytes, buffer, offset, ownership);
}

bool acquire_buffer_range(uint64_t va, uint64_t bytes, VkBuffer* buffer, uint64_t* offset, Object** owner) {
    if (!bytes || va > UINT64_MAX - bytes)
        return false;
    import_lock();
    bool found = false;
    for (Allocation* a = g_allocations; a; a = a->next)
        if (va >= a->start && bytes <= a->bytes && va - a->start <= a->bytes - bytes) {
            allocation_add_ref(a);
            *buffer = a->buffer;
            *offset = va - a->start;
            *owner = &a->header;
            found = true;
            break;
        }
    import_unlock();
    return found;
}

bool retain_gpu_allocations(Recording* recording) {
    import_lock();
    bool ok = true;
    for (Allocation* a = g_allocations; a && ok; a = a->next)
        ok = recording_hold(recording, a);
    import_unlock();
    return ok;
}

uint64_t va_table_device_address() {
    import_lock();
    const uint64_t d = va_ready() ? g_va_device : 0;
    import_unlock();
    return d;
}

bool resource_info(const void* resource, uint64_t* address, ResourceDesc* desc) {
    const auto* r = static_cast<const Resource*>(resource);
    if (r == nullptr || r->header.magic != rt::com::kObjectMagic ||
        r->header.vtable != g_vt_resource)
        return false;
    *address = r->address;
    *desc = r->desc;
    return true;
}

// ---- Images ------------------------------------------------------------------------------------

namespace {

constinit void* g_image_lock = nullptr;
constinit VkCommandPool g_oneshot_pool = VK_NULL_HANDLE;

VkFormat vk_format_of(uint32_t dxgi) {
    switch (dxgi) {
    case 2:  return VK_FORMAT_R32G32B32A32_SFLOAT;
    // Color formats the title creates as render targets / UAVs (boot a5: a 2560x1440
    // R32G32B32A32_UINT target it clears; a7: R32G32_UINT) or views in the SRV census. Integer formats get images
    // (clears, UAVs, copies) but are not RDNA draw targets (rt::color_target_format).
    case 3:  return VK_FORMAT_R32G32B32A32_UINT;
    case 11: return VK_FORMAT_R16G16B16A16_UNORM;
    case 12: return VK_FORMAT_R16G16B16A16_UINT;
    case 17: return VK_FORMAT_R32G32_UINT; // a 2560x1440 RT + UAV the title clears (boot a7)
    case 30: return VK_FORMAT_R8G8B8A8_UINT;
    case 36: return VK_FORMAT_R16G16_UINT;
    case 35: return VK_FORMAT_R16G16_UNORM;
    case 42: return VK_FORMAT_R32_UINT;
    case 56: return VK_FORMAT_R16_UNORM;
    case 57: return VK_FORMAT_R16_UINT;
    case 62: return VK_FORMAT_R8_UINT;
    case 10: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 16: return VK_FORMAT_R32G32_SFLOAT;
    case 24: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 26: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 27:
    case 28: return VK_FORMAT_R8G8B8A8_UNORM;
    case 29: return VK_FORMAT_R8G8B8A8_SRGB;
    // Depth-stencil families: the TYPELESS members are only accepted on depth resources (checked
    // below). The console keeps D32S8's stencil in a separate plane (rt::depth_planes); one
    // VK_FORMAT_D32_SFLOAT_S8_UINT image holds both aspects here (its SRVs, 21 R32_FLOAT_X8X24,
    // read the depth aspect).
    case 19:                                    // R32G8X24_TYPELESS
    case 20: return VK_FORMAT_D32_SFLOAT_S8_UINT; // D32_FLOAT_S8X24_UINT
    case 39: return VK_FORMAT_D32_SFLOAT;       // R32_TYPELESS
    case 40: return VK_FORMAT_D32_SFLOAT;
    case 53:                                    // R16_TYPELESS
    case 55: return VK_FORMAT_D16_UNORM;
    case 34: return VK_FORMAT_R16G16_SFLOAT; // a 512x512 RT + UAV the title clears (boot a3)
    case 41: return VK_FORMAT_R32_SFLOAT;
    case 49: return VK_FORMAT_R8G8_UNORM; // a 2048x2048 RT + UAV the title clears (boot a4)
    case 54: return VK_FORMAT_R16_SFLOAT;
    case 61: return VK_FORMAT_R8_UNORM;
    // A8_UNORM: the UI's text mask target (boot g1); A8_UNORM_KHR needs VK_KHR_maintenance5.
    case 65: return vkb::get().a8_unorm ? VK_FORMAT_A8_UNORM_KHR : VK_FORMAT_UNDEFINED;
    // Packed 16-bit formats, same bit layout in DXGI and Vulkan (B in bits 0-4): a 1024x4096
    // B5G5R5A1 render target the title clears (boot a10).
    case 85: return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case 86: return VK_FORMAT_A1R5G5B5_UNORM_PACK16;
    case 87: return VK_FORMAT_B8G8R8A8_UNORM;
    case 91: return VK_FORMAT_B8G8R8A8_SRGB;
    default: return VK_FORMAT_UNDEFINED;
    }
}

// Records `record` into a one-time command buffer, submits it and waits for the queue to go
// idle. Caller holds g_image_lock.
template <class F>
VkResult one_shot(F record) {
    const auto& b = vkb::get();
    if (g_oneshot_pool == VK_NULL_HANDLE) {
        VkCommandPoolCreateInfo pi{};
        pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = b.queue_family;
        const VkResult r = b.create_command_pool(b.device, &pi, nullptr, &g_oneshot_pool);
        if (r != VK_SUCCESS)
            return r;
    }
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = g_oneshot_pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkResult r = b.allocate_command_buffers(b.device, &ai, &cb);
    if (r != VK_SUCCESS)
        return r;
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    r = b.begin_command_buffer(cb, &bi);
    if (r == VK_SUCCESS) {
        record(cb);
        r = b.end_command_buffer(cb);
    }
    if (r == VK_SUCCESS) {
        VkCommandBufferSubmitInfo cbs{};
        cbs.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        cbs.commandBuffer = cb;
        VkSubmitInfo2 si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbs;
        r = vkb::submit_and_wait(&si, 1);
    }
    b.free_command_buffers(b.device, g_oneshot_pool, 1, &cb);
    return r;
}

void barrier_to_general(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier2 ib{};
    ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    ib.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ib.srcAccessMask = 0;
    ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = image;
    ib.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo di{};
    di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &ib;
    vkb::get().cmd_pipeline_barrier2(cb, &di);
}

void image_refuse(Resource* r, const char* why) {
    r->image_state = 2;
    Line()
        .str("d3d12_xs.dll: texture has no image backing: ")
        .str(why)
        .kv("dim", r->desc.dimension)
        .kv("format", r->desc.format)
        .kv("width", r->desc.width)
        .kv("height", r->desc.height)
        .kv("samples", r->desc.sample_count)
        .kv("flags", r->desc.flags)
        .emit();
}

// Creates the image and its device-local memory, and moves it to GENERAL. Caller holds
// g_image_lock.
void create_image_backing(Resource* r) {
    const auto& b = vkb::get();
    if (!b.images || r->desc.dimension != 3 || r->desc.width == 0 || r->desc.height == 0 ||
        r->desc.width > 16384 || r->desc.height > 16384) {
        image_refuse(r, "not a supported 2D texture");
        return;
    }
    const VkFormat format = vk_format_of(r->desc.format);
    const bool depth_resource = (r->desc.flags & 0x2) != 0; // ALLOW_DEPTH_STENCIL
    if (format != VK_FORMAT_UNDEFINED && (depth_stencil_aspects(format) != 0) != depth_resource) {
        image_refuse(r, "depth format without ALLOW_DEPTH_STENCIL, or the flag on a color format");
        return;
    }
    if (format == VK_FORMAT_UNDEFINED) {
        image_refuse(r, "DXGI format has no Vulkan mapping yet");
        return;
    }
    if (r->desc.sample_count > 1) {
        image_refuse(r, "multisampled textures are not supported yet");
        return;
    }
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {static_cast<uint32_t>(r->desc.width), r->desc.height, 1};
    ci.mipLevels = r->desc.mip_levels != 0 ? r->desc.mip_levels : 1;
    ci.arrayLayers = r->desc.depth_or_array_size != 0 ? r->desc.depth_or_array_size : 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
               VK_IMAGE_USAGE_SAMPLED_BIT;
    if (depth_resource)
        ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if ((r->desc.flags & 0x1) != 0) // ALLOW_RENDER_TARGET
        ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if ((r->desc.flags & 0x4) != 0) // ALLOW_UNORDERED_ACCESS
        ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    // 8-bit RGBA / BGRA images take views of both encodings (rt::srgb_twin): D3D12 renders and
    // samples one R8G8B8A8 resource through _UNORM and _UNORM_SRGB views (the title's grading pass
    // writes its intermediate through an SRGB view). The format list keeps the image compressible.
    VkFormat twins[2] = {format, static_cast<VkFormat>(rt::srgb_twin(static_cast<uint32_t>(format)))};
    VkImageFormatListCreateInfo formats{};
    if (twins[1] != 0) {
        formats.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
        formats.viewFormatCount = 2;
        formats.pViewFormats = twins;
        ci.pNext = &formats;
        ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
    VkImage image = VK_NULL_HANDLE;
    VkResult vr = b.create_image(b.device, &ci, nullptr, &image);
    if (vr != VK_SUCCESS) {
        Line().str("d3d12_xs.dll: vkCreateImage failed").kv("VkResult", static_cast<uint32_t>(vr)).emit();
        r->image_state = 2;
        return;
    }
    VkMemoryRequirements req{};
    b.image_memory_requirements(b.device, image, &req);
    uint32_t type = ~0u;
    for (uint32_t i = 0; i < b.memory.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) != 0 &&
            (b.memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
            type = i;
            break;
        }
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (type != ~0u) {
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        vr = b.allocate_memory(b.device, &mai, nullptr, &memory);
    } else {
        vr = VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    if (vr == VK_SUCCESS)
        vr = b.bind_image_memory(b.device, image, memory, 0);
    if (vr == VK_SUCCESS)
        vr = one_shot([&](VkCommandBuffer cb) {
            barrier_to_general(cb, image, depth_resource ? depth_stencil_aspects(format) : VK_IMAGE_ASPECT_COLOR_BIT);
        });
    if (vr != VK_SUCCESS) {
        Line().str("d3d12_xs.dll: image backing failed").kv("VkResult", static_cast<uint32_t>(vr)).emit();
        if (memory != VK_NULL_HANDLE)
            b.free_memory(b.device, memory, nullptr);
        b.destroy_image(b.device, image, nullptr);
        r->image_state = 2;
        return;
    }
    r->vk_image = image;
    r->vk_image_memory = memory;
    r->vk_format = format;
    r->image_state = 1;
    static constinit uint64_t made = 0;
    if (rt::should_log(rt::bump(&made), 32))
        Line()
            .str("d3d12_xs.dll: texture image created")
            .kv("width", r->desc.width)
            .kv("height", r->desc.height)
            .kv("mips", ci.mipLevels)
            .kv("layers", ci.arrayLayers)
            .kv("dxgi_format", r->desc.format)
            .kv("vk_format", static_cast<uint32_t>(format))
            .kv("bytes", req.size)
            .emit();
}

} // namespace

bool resource_image_owner(const void* resource, ImageRef* out);
VkFormat dxgi_vk_format(uint32_t dxgi) { return vk_format_of(dxgi); }
static_assert(rt::srgb_twin(VK_FORMAT_R8G8B8A8_UNORM) == VK_FORMAT_R8G8B8A8_SRGB &&
              rt::srgb_twin(VK_FORMAT_B8G8R8A8_SRGB) == VK_FORMAT_B8G8R8A8_UNORM);
static_assert(rt::color_target_format(VK_FORMAT_R8_UNORM) && rt::color_target_format(VK_FORMAT_A2B10G10R10_UNORM_PACK32) &&
              rt::color_target_format(VK_FORMAT_R16_SFLOAT) && rt::color_target_format(VK_FORMAT_R16G16B16A16_SFLOAT) &&
              rt::color_target_format(VK_FORMAT_R32_SFLOAT) && rt::color_target_format(VK_FORMAT_R32G32_SFLOAT) &&
              rt::color_target_format(VK_FORMAT_R32G32B32A32_SFLOAT) &&
              rt::color_target_format(VK_FORMAT_B10G11R11_UFLOAT_PACK32) &&
              !rt::color_target_format(VK_FORMAT_D32_SFLOAT) && !rt::color_target_format(VK_FORMAT_BC7_UNORM_BLOCK));
bool resource_image(const void* resource, ImageRef* out) {
    auto* r = const_cast<Resource*>(static_cast<const Resource*>(resource));
    if (r == nullptr || r->header.magic != rt::com::kObjectMagic ||
        r->header.vtable != g_vt_resource)
        return false;
    AcquireSRWLockExclusive(&g_image_lock);
    if (r->image_state == 0)
        create_image_backing(r);
    const bool ok = r->image_state == 1;
    if (ok)
        *out = ImageRef{r->vk_image, r->vk_format, static_cast<uint32_t>(r->desc.width),
                        r->desc.height, r->desc.mip_levels != 0 ? r->desc.mip_levels : 1u,
                        r->desc.depth_or_array_size != 0 ? r->desc.depth_or_array_size : 1u};
    ReleaseSRWLockExclusive(&g_image_lock);
    return ok;
}

namespace {

float half_to_float(uint16_t h) {
    const uint32_t s = (h >> 15) & 1, e = (h >> 10) & 0x1f, m = h & 0x3ff;
    float v;
    if (e == 0)
        v = static_cast<float>(m) * (1.0f / 16777216.0f); // subnormal: m * 2^-24
    else if (e == 31)
        v = m != 0 ? 0.0f : 65504.0f;
    else {
        uint32_t bits = ((e + 112) << 23) | (m << 13);
        __builtin_memcpy(&v, &bits, 4);
    }
    return s != 0 ? -v : v;
}
uint8_t to_u8(float v) {
    if (!(v > 0.0f))
        return 0;
    if (v >= 1.0f)
        return 255;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

} // namespace

namespace {

// Copies regions of `image` (GENERAL layout) into a host-visible buffer of `bytes` and returns
// them in `out`, after the queue went idle.
bool read_back(VkImage image, const VkBufferImageCopy* copies, uint32_t count, uint32_t bytes, void* out) {
    const auto& b = vkb::get();
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buf = VK_NULL_HANDLE;
    if (b.create_buffer(b.device, &bci, nullptr, &buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req{};
    b.buffer_memory_requirements(b.device, buf, &req);
    uint32_t type = ~0u;
    constexpr VkMemoryPropertyFlags kWant = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < b.memory.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) && (b.memory.memoryTypes[i].propertyFlags & kWant) == kWant) {
            type = i;
            break;
        }
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* mapped = nullptr;
    bool ok = false;
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    if (type != ~0u && b.allocate_memory(b.device, &mai, nullptr, &mem) == VK_SUCCESS &&
        b.bind_buffer_memory(b.device, buf, mem, 0) == VK_SUCCESS) {
        AcquireSRWLockExclusive(&g_image_lock);
        const VkResult vr = one_shot([&](VkCommandBuffer cb) {
            VkMemoryBarrier mb{};
            mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
            b.cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            b.cmd_copy_image_to_buffer(cb, image, VK_IMAGE_LAYOUT_GENERAL, buf, count, copies);
        });
        ReleaseSRWLockExclusive(&g_image_lock);
        if (vr == VK_SUCCESS && b.map_memory(b.device, mem, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS) {
            __builtin_memcpy(out, mapped, bytes);
            b.unmap_memory(b.device, mem);
            ok = true;
        }
    }
    if (mem != VK_NULL_HANDLE)
        b.free_memory(b.device, mem, nullptr);
    b.destroy_buffer(b.device, buf, nullptr);
    return ok;
}

} // namespace

// Reads `count` RGBA8 pixels (x, y pairs) of a title render target and logs them: a few
// texels instead of a 33 MB dump, so it finishes before a boot that is about to end. Returns
// false when the image cannot be read. An sRGB image gives its stored (encoded) bytes.
bool resource_probe_pixels(const void* resource, const uint32_t* xy, uint32_t count, uint32_t* rgba) {
    ImageRef img{};
    if (count == 0 || count > 16 || !resource_image(resource, &img) ||
        (img.format != VK_FORMAT_R8G8B8A8_UNORM && img.format != VK_FORMAT_R8G8B8A8_SRGB))
        return false;
    VkBufferImageCopy c[16]{};
    for (uint32_t i = 0; i < count; ++i) {
        c[i].bufferOffset = 4 * i;
        c[i].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c[i].imageOffset = {static_cast<int32_t>(xy[2 * i]), static_cast<int32_t>(xy[2 * i + 1]), 0};
        c[i].imageExtent = {1, 1, 1};
    }
    return read_back(img.image, c, count, 4 * count, rgba);
}

// Reads `count` (x, y) pixels of one mip and slice of a depth resource's image: the stored depth
// (D32: the float's bits; D16: the 16-bit value) and the stencil (0 for formats without one).
bool resource_probe_depth(const void* resource, const uint32_t* xy, uint32_t count, uint32_t mip,
                          uint32_t layer, uint32_t* depth, uint32_t* stencil) {
    ImageRef img{};
    if (count == 0 || count > 16 || !resource_image(resource, &img) || mip >= img.mips ||
        layer >= img.layers)
        return false;
    const VkImageAspectFlags aspects = depth_stencil_aspects(img.format);
    if (aspects == 0)
        return false;
    // Depth and stencil copies at 4-byte strides (copies of depth-stencil aspects start at
    // multiples of 4): depth words first, stencil words after.
    VkBufferImageCopy c[32]{};
    uint32_t n = 0;
    for (uint32_t a = 0; a < 2; ++a) {
        const VkImageAspectFlags aspect = a == 0 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
        if ((aspects & aspect) == 0)
            continue;
        for (uint32_t i = 0; i < count; ++i, ++n) {
            c[n].bufferOffset = 4 * (a * 16 + i);
            c[n].imageSubresource = {aspect, mip, layer, 1};
            c[n].imageOffset = {static_cast<int32_t>(xy[2 * i]), static_cast<int32_t>(xy[2 * i + 1]), 0};
            c[n].imageExtent = {1, 1, 1};
        }
    }
    uint32_t words[32] = {};
    if (!read_back(img.image, c, n, sizeof words, words))
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        depth[i] = img.format == VK_FORMAT_D16_UNORM ? words[i] & 0xffff : words[i];
        stencil[i] = (aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0 ? words[16 + i] & 0xff : 0;
    }
    return true;
}

bool resource_dump_ppm(const void* resource, const char* kind) {
    ImageRef img{};
    if (!resource_image(resource, &img))
        return false;
    const auto& b = vkb::get();
    uint32_t bpp = 0;
    switch (img.format) {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        bpp = 4;
        break;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        bpp = 8;
        break;
    default:
        Line().str("d3d12_xs.dll: frame dump: format not handled").kv("vk_format", static_cast<uint32_t>(img.format)).emit();
        return false;
    }
    const uint64_t bytes = static_cast<uint64_t>(img.width) * img.height * bpp;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buf = VK_NULL_HANDLE;
    VkResult vr = b.create_buffer(b.device, &bci, nullptr, &buf);
    if (vr != VK_SUCCESS)
        return false;
    VkMemoryRequirements req{};
    b.buffer_memory_requirements(b.device, buf, &req);
    uint32_t type = ~0u;
    constexpr VkMemoryPropertyFlags kWant =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < b.memory.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) != 0 &&
            (b.memory.memoryTypes[i].propertyFlags & kWant) == kWant) {
            type = i;
            break;
        }
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* mapped = nullptr;
    bool ok = false;
    if (type != ~0u) {
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        vr = b.allocate_memory(b.device, &mai, nullptr, &mem);
        if (vr == VK_SUCCESS)
            vr = b.bind_buffer_memory(b.device, buf, mem, 0);
        if (vr == VK_SUCCESS) {
            AcquireSRWLockExclusive(&g_image_lock);
            vr = one_shot([&](VkCommandBuffer cb) {
                VkBufferImageCopy c{};
                c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                c.imageExtent = {img.width, img.height, 1};
                // Make everything written so far visible to the copy.
                VkMemoryBarrier mb{};
                mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
                mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
                b.cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr,
                                       0, nullptr);
                b.cmd_copy_image_to_buffer(cb, img.image, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &c);
            });
            ReleaseSRWLockExclusive(&g_image_lock);
        }
        if (vr == VK_SUCCESS)
            vr = b.map_memory(b.device, mem, 0, VK_WHOLE_SIZE, 0, &mapped);
        if (vr == VK_SUCCESS && mapped != nullptr) {
            char head[48];
            uint32_t hn = 0;
            const char* p = "P6\n";
            for (; *p != 0; ++p)
                head[hn++] = *p;
            auto put = [&](uint32_t v) {
                char t[12];
                uint32_t n = 0;
                do {
                    t[n++] = static_cast<char>('0' + v % 10);
                    v /= 10;
                } while (v != 0);
                while (n != 0)
                    head[hn++] = t[--n];
            };
            put(img.width);
            head[hn++] = ' ';
            put(img.height);
            head[hn++] = '\n';
            for (const char* q = "255\n"; *q != 0; ++q)
                head[hn++] = *q;
            const uint64_t total = hn + static_cast<uint64_t>(img.width) * img.height * 3;
            auto* ppm = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), 0, total));
            if (ppm != nullptr) {
                __builtin_memcpy(ppm, head, hn);
                uint8_t* o = ppm + hn;
                const auto* src = static_cast<const uint8_t*>(mapped);
                const uint64_t px = static_cast<uint64_t>(img.width) * img.height;
                uint64_t nonzero = 0;
                for (uint64_t i = 0; i < px; ++i, o += 3, src += bpp) {
                    switch (img.format) {
                    case VK_FORMAT_B8G8R8A8_UNORM:
                    case VK_FORMAT_B8G8R8A8_SRGB:
                        o[0] = src[2], o[1] = src[1], o[2] = src[0];
                        break;
                    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: {
                        uint32_t v;
                        __builtin_memcpy(&v, src, 4);
                        o[0] = static_cast<uint8_t>((v & 0x3ff) >> 2);
                        o[1] = static_cast<uint8_t>(((v >> 10) & 0x3ff) >> 2);
                        o[2] = static_cast<uint8_t>(((v >> 20) & 0x3ff) >> 2);
                        break;
                    }
                    case VK_FORMAT_R16G16B16A16_SFLOAT: {
                        uint16_t h[3];
                        __builtin_memcpy(h, src, 6);
                        o[0] = to_u8(half_to_float(h[0]));
                        o[1] = to_u8(half_to_float(h[1]));
                        o[2] = to_u8(half_to_float(h[2]));
                        break;
                    }
                    default:
                        o[0] = src[0], o[1] = src[1], o[2] = src[2];
                    }
                    nonzero += (o[0] | o[1] | o[2]) != 0;
                }
                const uint64_t hash = dump_blob(kind, ppm, total);
                Line()
                    .str("d3d12_xs.dll: frame dump")
                    .kv("width", img.width)
                    .kv("height", img.height)
                    .kv("vk_format", static_cast<uint32_t>(img.format))
                    .kv("nonblack_pixels", nonzero)
                    .kv("hash", hash)
                    .emit();
                HeapFree(GetProcessHeap(), 0, ppm);
                ok = true;
            }
            b.unmap_memory(b.device, mem);
        }
    }
    if (!ok)
        Line().str("d3d12_xs.dll: frame dump failed").kv("VkResult", static_cast<uint32_t>(vr)).emit();
    if (mem != VK_NULL_HANDLE)
        b.free_memory(b.device, mem, nullptr);
    b.destroy_buffer(b.device, buf, nullptr);
    return ok;
}

void resource_setup() {
    init_vtable(g_vt_allocation);
    g_vt_allocation[1] = reinterpret_cast<void*>(&allocation_add_ref);
    g_vt_allocation[2] = reinterpret_cast<void*>(&allocation_release);
    init_vtable(g_vt_resource, "ID3D12Resource");
    g_vt_resource[6] = reinterpret_cast<void*>(&object_set_name);
    g_vt_resource[1] = reinterpret_cast<void*>(&resource_add_ref);
    g_vt_resource[2] = reinterpret_cast<void*>(&resource_release);
    g_vt_resource[7] = reinterpret_cast<void*>(&resource_get_device);
    g_vt_resource[8] = reinterpret_cast<void*>(&resource_map);
    g_vt_resource[9] = reinterpret_cast<void*>(&resource_unmap);
    g_vt_resource[10] = reinterpret_cast<void*>(&resource_get_desc);
    g_vt_resource[11] = reinterpret_cast<void*>(&resource_gpu_address);
}

static HRESULT create_resource_at(uint64_t address, const ResourceDesc* desc,
                                  uint32_t initial_state, const void* clear_value, const void* riid,
                                  void** out, bool owned = false, bool title_heap = false) {
    void* caller = __builtin_return_address(0);
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kResourceIid)) {
        Line()
            .str("d3d12_xs.dll: placed resource riid=")
            .guid(riid)
            .str(" unknown, stopping")
            .emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreatePlacedResourceX(unknown riid)", caller,
                 address, reinterpret_cast<uint64_t>(desc), initial_state,
                 reinterpret_cast<uint64_t>(riid));
    }
    if (desc == nullptr || address == 0 ||
        (desc->dimension == 1 && (!desc->width || address > UINT64_MAX - desc->width)))
        return kInvalidArg;
    (void)clear_value;
    g_create_stage = "object alloc";
    g_create_thread = GetCurrentThreadId();
    auto* r = static_cast<Resource*>(resource_object_alloc(sizeof(Resource)));
    if (r == nullptr)
        return kOutOfMemory;
    *r = Resource{{g_vt_resource, "d3d12_xs.dll", "ID3D12Resource(placed)", &kResourceIid},
                  *desc,
                  address,
                  initial_state,
                  1,
                  VK_NULL_HANDLE,
                  0,
                  owned,
                  title_heap,
                  nullptr,
                  VK_NULL_HANDLE,
                  VK_NULL_HANDLE,
                  VK_FORMAT_UNDEFINED,
                  0};
    int64_t t0 = 0, t1 = 0, t2 = 0;
    QueryPerformanceCounter(&t0);
    g_create_stage = "import lock";
    import_lock();
    QueryPerformanceCounter(&t1);
    g_create_stage = "import";
    live_add(r);
    // Buffers are imported at creation: shaders may reach them through raw addresses, which
    // must be in the VA table before any dispatch.
    const bool imported = desc->dimension == 1 && import_backing(r);
    import_unlock();
    g_create_stage = "after import";
    QueryPerformanceCounter(&t2);
    {
        // Diagnostic: imports (or the wait for the import lock) taking over 50 ms.
        static constinit int64_t freq = 0;
        if (freq == 0)
            QueryPerformanceFrequency(&freq);
        const int64_t wait_ms = (t1 - t0) * 1000 / freq, hold_ms = (t2 - t1) * 1000 / freq;
        // Cumulative cost of creation-time imports, every 1024 placed resources.
        static constinit int64_t total_ticks = 0, total_wait = 0;
        static constinit uint64_t total = 0;
        total_ticks += t2 - t1;
        total_wait += t1 - t0;
        if ((++total & 1023) == 0)
            Line().str("d3d12_xs.dll: placed-resource imports so far").kv("resources", total)
                .kv("import_ms", static_cast<uint64_t>(total_ticks * 1000 / freq))
                .kv("lock_wait_ms", static_cast<uint64_t>(total_wait * 1000 / freq)).emit();
        if (wait_ms > 50 || hold_ms > 50)
            Line().str("d3d12_xs.dll: slow placed-resource import").kv("wait_ms", wait_ms)
                .kv("hold_ms", hold_ms).kv("at", address).kv("width", desc->width)
                .kv("dim", desc->dimension).kv("imported", imported ? 1 : 0).emit();
    }
    static constinit uint64_t created = 0;
    static constinit uint64_t bytes = 0;
    const uint64_t n = rt::bump(&created);
    const uint64_t total =
        __atomic_add_fetch(&bytes, desc->dimension == 1 ? desc->width : 0, __ATOMIC_RELAXED);
    if (rt::should_log(n, 64))
        Line()
            .str("d3d12_xs.dll: placed resource #")
            .dec(n)
            .kv("at", address)
            .kv("dim", desc->dimension)
            .kv("width", desc->width)
            .kv("height", desc->height)
            .kv("depth_or_array", desc->depth_or_array_size)
            .kv("mips", desc->mip_levels)
            .kv("format", desc->format)
            .kv("flags", desc->flags)
            .kv("state", initial_state)
            .kv("buffer_bytes_total", total)
            .emit();
    g_create_stage = "watch";
    if (resource_pool())
        resource_watch_protect(r);
    g_create_stage = nullptr;
    *out = r;
    return kOk;
}

const char* create_stage(uint32_t* thread) {
    *thread = g_create_thread;
    return g_create_stage;
}

HRESULT create_placed_resource_at(uint64_t address, const ResourceDesc* desc,
                                  uint32_t initial_state, const void* clear_value, const void* riid,
                                  void** out) {
    return create_resource_at(address, desc, initial_state, clear_value, riid, out);
}

// Console slot 127: arguments as the title passes them at exe+0x14193e1b4 (heap properties,
// heap flags, desc, initial state, clear value, then three zero arguments, riid, out): the
// public CreateCommittedResource3 shape (protected session, castable format count and list).
// The ten-argument match is the evidence; that the fifth is a state rather than a barrier
// layout is ASSUMED (the first title call passes 3 = D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS for
// a UAV-capable target, which as a resource state would be a meaningless vertex|index mix). The
// memory: resource_bound_bytes(desc) from the title's XMem hook (see XMemHooks), or zeroed
// VirtualAlloc pages when the process has no hooks.
HRESULT create_committed_resource(const uint32_t* heap_properties, uint32_t heap_flags,
                                  const ResourceDesc* desc, uint32_t initial_state,
                                  const void* clear_value, const void* protected_session,
                                  uint32_t castable_count, const void* castable_formats,
                                  const void* riid, void** out, void* caller) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (desc == nullptr || heap_properties == nullptr)
        return kInvalidArg;
    if (protected_session != nullptr)
        rt::stub("d3d12_xs.dll", "ID3D12Device(x)::slot 127 (protected session)", caller,
                 reinterpret_cast<uint64_t>(protected_session), 0, 0, 0);
    const uint64_t bytes = resource_bound_bytes(*desc);
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 32))
        Line()
            .str("d3d12_xs.dll: committed resource #")
            .dec(n)
            .kv("heap_type", heap_properties[0])
            .kv("heap_flags", heap_flags)
            .kv("dim", desc->dimension)
            .kv("width", desc->width)
            .kv("height", desc->height)
            .kv("depth_or_array", desc->depth_or_array_size)
            .kv("mips", desc->mip_levels)
            .kv("format", desc->format)
            .kv("layout", desc->layout)
            .kv("flags", desc->flags)
            .kv("state", initial_state)
            .kv("castable", castable_count)
            .kv("bytes", bytes)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
    (void)castable_formats;
    if (bytes == 0)
        return kInvalidArg;
    const XMemHooks* hooks = title_hooks();
    void* memory = hooks != nullptr
                       ? hooks->alloc(bytes, kCommittedAttributes)
                       : VirtualAlloc(nullptr, bytes, 0x3000 /* MEM_COMMIT | MEM_RESERVE */, 0x04);
    if (memory == nullptr)
        return kOutOfMemory;
    if ((reinterpret_cast<uint64_t>(memory) & 0xffff) != 0)
        Line()
            .str("d3d12_xs.dll: committed resource memory is not 64 KiB aligned")
            .kv("at", reinterpret_cast<uint64_t>(memory))
            .emit();
    void* resource = nullptr;
    const HRESULT hr = create_resource_at(reinterpret_cast<uint64_t>(memory), desc, initial_state,
                                          clear_value, riid, &resource, true, hooks != nullptr);
    if (hr != kOk) {
        if (hooks != nullptr)
            hooks->free(memory, kCommittedAttributes);
        else
            VirtualFree(memory, 0, 0x8000);
        return hr;
    }
    static_cast<Resource*>(resource)->owned = true;
    static_cast<Resource*>(resource)->title_heap = hooks != nullptr;
    static_cast<Resource*>(resource)->header.name = "ID3D12Resource(committed)";
    *out = resource;
    return kOk;
}

// Console slot 74. The title allocates physical pages (XMemAllocatePhysicalPages, flags 0x380),
// reserves and maps them (6.5 GB, 0x185c0 pages, at exe+0x141e6c22d..0x141e6c295), then calls
// slot 74(address, page count, out) and keeps *out in a zeroed 16-byte global (0x1471bfcc8). The
// shape matches registering a page pool with the GPU (memory later used by tiled or streamed
// resources); the name and the meaning of *out are ASSUMED. Recorded: the range, for the GPU
// virtual address scheme (ADR-0002); nothing is imported into Vulkan yet (E3b: about 100 ms per
// GiB, done when the GPU first needs it). *out gets the pool's index as a uint32_t, which is
// safe whether the field is 4 or 8 bytes wide (the global starts zeroed).
constexpr uint32_t kMaxPools = 64;
struct MemoryPool {
    uint64_t address;
    uint64_t pages;
};
constinit MemoryPool g_pools[kMaxPools] = {};
constinit uint32_t g_pool_count = 0;

HRESULT register_memory_pool(uint64_t address, uint32_t pages, void* out, void* caller) {
    Line()
        .str("d3d12_xs.dll: memory pool (slot 74)")
        .kv("address", address)
        .kv("pages", pages)
        .kv("bytes", static_cast<uint64_t>(pages) * (64 << 10))
        .kv("index", g_pool_count)
        .kv("caller", reinterpret_cast<uint64_t>(caller))
        .emit();
    if (address == 0 || pages == 0 || (address & 0xffff) != 0)
        return kInvalidArg;
    if (g_pool_count == kMaxPools)
        rt::stub("d3d12_xs.dll", "ID3D12Device(x)::slot 74 (more than 64 pools)", caller, address,
                 pages, 0, 0);
    const uint32_t index = __atomic_fetch_add(&g_pool_count, 1, __ATOMIC_RELAXED);
    g_pools[index] = MemoryPool{address, pages};
    if (out != nullptr)
        *static_cast<uint32_t*>(out) = index;
    return kOk;
}

// GPU-only page mappings (queue slot 31: runs of pool pages mapped at GPU addresses without a CPU
// mapping) as CPU aliases: the pool registered with slot 74 is the title's CPU view of the same
// physical pages (XMemMapPhysicalPages of all 0x185c0 pages at the pool address, right before
// slot 74: boot t2-pages), so pool page p is at pool + p * 64 KiB. The table follows the updates
// as the title makes them (on the CPU timeline; their GPU-queue ordering is not modelled,
// ASSUMED harmless while the title maps before it records the work that reads the pages).
constinit rt::PageAliasTable<19> g_gpu_alias{};
constinit void* g_alias_lock = nullptr;

bool gpu_alias_map(uint64_t pool, uint64_t pool_page, uint64_t va, uint64_t pages) {
    const uint32_t count = __atomic_load_n(&g_pool_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < count && i < kMaxPools; ++i)
        if (g_pools[i].address == pool && pool_page <= g_pools[i].pages && pages <= g_pools[i].pages - pool_page) {
            AcquireSRWLockExclusive(&g_alias_lock);
            const bool ok = g_gpu_alias.map(va, pool + (pool_page << 16), pages);
            ReleaseSRWLockExclusive(&g_alias_lock);
            return ok;
        }
    return false;
}

void gpu_alias_unmap(uint64_t va, uint64_t pages) {
    AcquireSRWLockExclusive(&g_alias_lock);
    g_gpu_alias.unmap(va, pages);
    ReleaseSRWLockExclusive(&g_alias_lock);
}

bool gpu_alias_run(uint64_t va, uint64_t bytes, uint64_t* cpu, uint64_t* run_bytes) {
    AcquireSRWLockExclusive(&g_alias_lock);
    const bool ok = g_gpu_alias.size() != 0 && g_gpu_alias.run(va, bytes, cpu, run_bytes);
    ReleaseSRWLockExclusive(&g_alias_lock);
    return ok;
}

bool gpu_alias_resolve(uint64_t va, uint64_t bytes, uint64_t* cpu) {
    AcquireSRWLockExclusive(&g_alias_lock);
    const bool ok = g_gpu_alias.size() != 0 && g_gpu_alias.resolve(va, bytes, cpu);
    ReleaseSRWLockExclusive(&g_alias_lock);
    return ok;
}

} // namespace d3d

// ---- On-demand imports of title memory and the descriptor arena ------------------------------------
namespace d3d {

// True when a live GPU allocation (an import of title memory) overlaps [va, va + bytes): the GPU
// would still see the pages it imported, whatever the CPU mapping is now.
bool allocation_overlaps(uint64_t va, uint64_t bytes) {
    import_lock();
    bool overlap = false;
    for (Allocation* a = g_allocations; a != nullptr && !overlap; a = a->next)
        overlap = va < a->start + a->bytes && a->start < va + bytes;
    import_unlock();
    return overlap;
}

// Makes [va, va + bytes) reachable by shaders: when no allocation covers it, imports the title's
// committed memory around it (the whole VirtualAlloc allocation when that is 64 KiB aligned and
// fully committed, else the 64 KiB pages around the range) as an allocation without resource
// owners. Measured on the title's first draw: its vertex and descriptor memory lies in fully
// committed 64 KiB-granular regions (guest range probe), so the import is zero-copy and coherent.
// LIFETIME: the import holds a reference of its own and is never released (the title's XMem frees
// are not tracked); recordings retain it like every live allocation (retain_gpu_allocations).
// A title that frees and reuses such memory for something else gets a partial-overlap refusal
// instead of a wrong mapping. Tracked limitation.
bool va_import_guest(uint64_t va, uint64_t bytes, Recording* recording) {
    if (!bytes || va > UINT64_MAX - bytes || !recording || !vkb::get().external_memory_host)
        return false;
    uint64_t device = 0;
    if (va_to_device(va, bytes, &device, recording)) // covered already: just retain it
        return true;
    // A GPU-only page mapping has no CPU pages of its own: its alias in the pool's view is imported.
    uint64_t alias = 0;
    const bool aliased = gpu_alias_resolve(va, bytes, &alias);
    Resource pseudo{};
    pseudo.header.magic = rt::com::kObjectMagic;
    pseudo.address = aliased ? alias : va;
    pseudo.desc.dimension = 1;
    pseudo.desc.width = bytes;
    import_lock();
    const bool imported = import_range(&pseudo, kVaPage);
    import_unlock();
    if (!imported)
        return false;
    // The import was created with one reference (the pseudo owner's). The recording takes its own;
    // dropping ours leaves the recording as the only owner, so the allocation is unmapped and
    // released when the recording retires (allocation_release unmaps it from the VA table).
    Allocation* a = pseudo.allocation;
    const bool held = a != nullptr && recording_hold(recording, a);
    if (a != nullptr)
        allocation_release(a);
    static constinit uint64_t imports = 0;
    if (rt::should_log(rt::bump(&imports), 16))
        Line().str("d3d12_xs.dll: on-demand guest import (held by the recording)").kv("va", va).kv("bytes", bytes).kv("alias", aliased ? alias : 0).kv("held", held ? 1u : 0u).emit();
    return held && va_to_device(va, bytes, &device, recording);
}

// Descriptor arena: a layer-owned host-visible buffer mapped into the guest VA space at a
// reserved range, for descriptors the layer builds itself (the vertex fetch table). It is divided
// into 4 KiB chunks: a recording takes chunks as it needs them and holds them like any other GPU
// object, so a chunk returns to the free set only when the submissions that read it have retired
// (or the list is reset without being submitted). With no free chunk the allocation is refused,
// loudly. Size: 64 MiB, or D3D12XS_ARENA_BYTES (64 KiB granularity; for tests). The range is
// reserved in the process (VirtualAlloc MEM_RESERVE) so the title cannot allocate over it; it
// lies above 4 GiB (the vertex shader's table pointer is 64-bit).
constexpr uint64_t kArenaDefaultBytes = 64ull << 20, kArenaVa = 0xfe00000000ull;
constexpr uint32_t kChunkBytes = 4096;
struct ArenaChunk {
    Object header;
    uint32_t refs; // 0: free
};
constinit uint8_t* g_arena_host = nullptr;
constinit uint64_t g_arena_va = 0, g_arena_bytes = 0;
constinit ArenaChunk* g_chunks = nullptr;
constinit uint32_t g_chunk_count = 0, g_chunk_next = 0;
constinit void* g_arena_lock = nullptr;
constinit void* g_vt_chunk[kSlots] = {};

static uint32_t chunk_add_ref(ArenaChunk* c) {
    return __atomic_add_fetch(&c->refs, 1, __ATOMIC_ACQ_REL);
}
static uint32_t chunk_release(ArenaChunk* c) {
    return __atomic_sub_fetch(&c->refs, 1, __ATOMIC_ACQ_REL);
}

static uint64_t arena_configured_bytes() {
    char v[24] = {};
    const rt::DWORD n = GetEnvironmentVariableA("D3D12XS_ARENA_BYTES", v, sizeof v);
    uint64_t bytes = 0;
    for (rt::DWORD i = 0; i < n && n < sizeof v && v[i] >= '0' && v[i] <= '9'; ++i)
        bytes = bytes * 10 + static_cast<uint64_t>(v[i] - '0');
    if (bytes == 0 || bytes > kArenaDefaultBytes)
        return kArenaDefaultBytes;
    return (bytes + 0xffff) & ~0xffffull;
}

static bool arena_create() {
    const auto& b = vkb::get();
    g_arena_bytes = arena_configured_bytes();
    if (!b.buffer_device_address || !va_table_device_address())
        return false;
    // Reserve the guest range (fail: another range).
    uint64_t va = kArenaVa;
    for (int i = 0; i < 8; ++i, va += 0x10000000ull)
        if (VirtualAlloc(reinterpret_cast<void*>(va), g_arena_bytes, 0x2000 /* MEM_RESERVE */, 1))
            break;
        else if (i == 7)
            return false;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = g_arena_bytes;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (b.create_buffer(b.device, &bci, nullptr, &buffer) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req{};
    b.buffer_memory_requirements(b.device, buffer, &req);
    const uint32_t type = find_type(req.memoryTypeBits);
    VkMemoryAllocateFlagsInfo flags{};
    flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &flags;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* host = nullptr;
    if (type == ~0u || b.allocate_memory(b.device, &mai, nullptr, &memory) != VK_SUCCESS ||
        b.bind_buffer_memory(b.device, buffer, memory, 0) != VK_SUCCESS ||
        b.map_memory(b.device, memory, 0, VK_WHOLE_SIZE, 0, &host) != VK_SUCCESS) {
        Line().str("d3d12_xs.dll: descriptor arena allocation failed").emit();
        return false;
    }
    VkBufferDeviceAddressInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    ai.buffer = buffer;
    const uint64_t device = b.buffer_device_address_of(b.device, &ai);
    import_lock();
    const bool mapped = g_va.map(va, g_arena_bytes, device);
    import_unlock();
    if (!mapped)
        return false;
    g_arena_host = static_cast<uint8_t*>(host);
    g_arena_va = va;
    Line().str("d3d12_xs.dll: descriptor arena").kv("va", va).kv("bytes", g_arena_bytes).emit();
    return true;
}

// `bytes` (rounded to 16, at most one chunk) of zeroed arena memory owned by `recording`: host
// pointer and guest VA. False when no chunk is free.
bool arena_alloc(Recording* recording, uint64_t bytes, uint8_t** host, uint64_t* va) {
    bytes = (bytes + 15) & ~15ull;
    if (!recording || bytes == 0 || bytes > kChunkBytes)
        return false;
    AcquireSRWLockExclusive(&g_arena_lock);
    bool ok = g_arena_host != nullptr || arena_create();
    if (ok && g_chunks == nullptr) {
        g_chunk_count = static_cast<uint32_t>(g_arena_bytes / kChunkBytes);
        g_chunks = static_cast<ArenaChunk*>(
            HeapAlloc(GetProcessHeap(), 8, g_chunk_count * sizeof(ArenaChunk)));
        ok = g_chunks != nullptr;
        if (ok) {
            init_vtable(g_vt_chunk, "descriptor-arena-chunk");
            g_vt_chunk[1] = reinterpret_cast<void*>(&chunk_add_ref);
            g_vt_chunk[2] = reinterpret_cast<void*>(&chunk_release);
            for (uint32_t i = 0; i < g_chunk_count; ++i)
                g_chunks[i].header = {g_vt_chunk, "d3d12_xs.dll", "descriptor-arena-chunk", &rt::kIUnknown};
        }
    }
    auto* chunk = ok ? static_cast<ArenaChunk*>(recording->arena_chunk) : nullptr;
    if (ok && (chunk == nullptr || recording->arena_used + bytes > kChunkBytes)) {
        chunk = nullptr;
        for (uint32_t k = 0; k < g_chunk_count; ++k) {
            const uint32_t i = (g_chunk_next + k) % g_chunk_count;
            if (__atomic_load_n(&g_chunks[i].refs, __ATOMIC_ACQUIRE) == 0) {
                chunk = &g_chunks[i];
                g_chunk_next = i + 1;
                break;
            }
        }
        ok = chunk != nullptr && recording_hold(recording, chunk);
        if (ok) {
            recording->arena_chunk = chunk;
            recording->arena_used = 0;
        }
    }
    if (ok) {
        const uint64_t at = static_cast<uint64_t>(chunk - g_chunks) * kChunkBytes + recording->arena_used;
        *host = g_arena_host + at;
        *va = g_arena_va + at;
        recording->arena_used += static_cast<uint32_t>(bytes);
        for (uint64_t i = 0; i < bytes; ++i)
            (*host)[i] = 0;
    }
    ReleaseSRWLockExclusive(&g_arena_lock);
    return ok;
}

void* resource_rendered_at(uint64_t address, ImageRef* out) {
    Resource* found = nullptr;
    import_lock();
    for (auto* r : g_live) {
        if (r == nullptr || r->address != address || r->image_state != 1 || (r->desc.flags & 0x1) == 0)
            continue;
        // Never resurrect a resource whose last reference is being released.
        uint32_t refs = __atomic_load_n(&r->refs, __ATOMIC_ACQUIRE);
        while (refs != 0 && !__atomic_compare_exchange_n(&r->refs, &refs, refs + 1, false,
                                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        }
        if (refs != 0) {
            found = r;
            break;
        }
    }
    import_unlock();
    if (found != nullptr && !resource_image(found, out)) {
        resource_release(found);
        return nullptr;
    }
    return found;
}

// The borrowed image of a title texture, with the owner that keeps it alive.
bool resource_render_target(const void* resource, ImageRef* out) {
    return resource_image(resource, out);
}
bool resource_is_live(const void* p) {
    return live_contains(p);
}

uint32_t import_lock_owner() {
    return g_import_owner;
}

} // namespace d3d
