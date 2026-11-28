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
#include <rt/va_table.hpp>

#include "objects.hpp"
#include "../include/xruntime_memory.h"
#include "recording.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
__declspec(dllimport) void* VirtualAlloc(void*, size_t, rt::DWORD, rt::DWORD);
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
    AcquireSRWLockExclusive(&g_import_lock);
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
    ReleaseSRWLockExclusive(&g_import_lock);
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

uint32_t resource_release(Resource* r) {
    const uint32_t left = __atomic_sub_fetch(&r->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        AcquireSRWLockExclusive(&g_import_lock);
        live_remove(r);
        ReleaseSRWLockExclusive(&g_import_lock);
        if (r->allocation)
            allocation_release(r->allocation);
        else if (r->owned && r->title_heap)
            title_hooks()->free(reinterpret_cast<void*>(r->address), kCommittedAttributes);
        else if (r->owned)
            VirtualFree(reinterpret_cast<void*>(r->address), 0, 0x8000);
        HeapFree(GetProcessHeap(), 0, r);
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

ResourceDesc* resource_get_desc(ResourceDesc* ret, Resource* r) {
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
    AcquireSRWLockExclusive(&g_import_lock);
    const Allocation* a = r->allocation;
    *info = {sizeof(*info),
             (a->owners ? 1u : 0u) | (a->borrowers ? 2u : 0u) | (a->in_table ? 4u : 0u), a->start,
             a->bytes, a->device};
    ReleaseSRWLockExclusive(&g_import_lock);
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
        AcquireSRWLockExclusive(&g_import_lock);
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
        ReleaseSRWLockExclusive(&g_import_lock);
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
    AcquireSRWLockExclusive(&g_import_lock);
    const bool ok = r->vk_buffer != VK_NULL_HANDLE || import_backing(r);
    ReleaseSRWLockExclusive(&g_import_lock);
    if (!ok)
        return false;
    *buffer = r->vk_buffer;
    *offset = r->vk_offset;
    return true;
}

bool va_to_device(uint64_t va, uint64_t bytes, uint64_t* device, Recording* ownership) {
    if (!bytes || va > UINT64_MAX - bytes)
        return false;
    AcquireSRWLockExclusive(&g_import_lock);
    bool ok = false;
    for (Allocation* a = g_allocations; a; a = a->next)
        if (a->device && va >= a->start && bytes <= a->bytes && va - a->start <= a->bytes - bytes) {
            ok = !ownership || recording_hold(ownership, a);
            if (ok)
                *device = a->device + (va - a->start);
            break;
        }
    ReleaseSRWLockExclusive(&g_import_lock);
    return ok;
}

bool va_to_buffer(uint64_t va, uint64_t bytes, VkBuffer* buffer, uint64_t* offset,
                  Recording* ownership) {
    if (!bytes || va > UINT64_MAX - bytes)
        return false;
    AcquireSRWLockExclusive(&g_import_lock);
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
    ReleaseSRWLockExclusive(&g_import_lock);
    return ok;
}

bool acquire_buffer_range(uint64_t va, uint64_t bytes, VkBuffer* buffer, uint64_t* offset, Object** owner) {
    if (!bytes || va > UINT64_MAX - bytes)
        return false;
    AcquireSRWLockExclusive(&g_import_lock);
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
    ReleaseSRWLockExclusive(&g_import_lock);
    return found;
}

bool retain_gpu_allocations(Recording* recording) {
    AcquireSRWLockExclusive(&g_import_lock);
    bool ok = true;
    for (Allocation* a = g_allocations; a && ok; a = a->next)
        ok = recording_hold(recording, a);
    ReleaseSRWLockExclusive(&g_import_lock);
    return ok;
}

uint64_t va_table_device_address() {
    AcquireSRWLockExclusive(&g_import_lock);
    const uint64_t d = va_ready() ? g_va_device : 0;
    ReleaseSRWLockExclusive(&g_import_lock);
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

void resource_setup() {
    init_vtable(g_vt_allocation);
    g_vt_allocation[1] = reinterpret_cast<void*>(&allocation_add_ref);
    g_vt_allocation[2] = reinterpret_cast<void*>(&allocation_release);
    init_vtable(g_vt_resource);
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
    auto* r = static_cast<Resource*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Resource)));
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
                  nullptr};
    AcquireSRWLockExclusive(&g_import_lock);
    live_add(r);
    // Buffers are imported at creation: shaders may reach them through raw addresses, which
    // must be in the VA table before any dispatch.
    if (desc->dimension == 1)
        import_backing(r);
    ReleaseSRWLockExclusive(&g_import_lock);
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
    *out = r;
    return kOk;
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

} // namespace d3d
