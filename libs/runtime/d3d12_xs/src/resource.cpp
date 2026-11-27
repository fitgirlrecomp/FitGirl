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
// Known gap: Release destroys the Vulkan objects at once (no deferred destruction for work
// still in flight).
//
// Slots (public ID3D12Resource; IUnknown 0-2, ID3D12Object 3-6, ID3D12DeviceChild 7):
//    7 GetDevice   8 Map(subresource, readRange, void** data) -> the address (+ nothing: the
//    whole resource is mapped)   9 Unmap: nothing to do   10 GetDesc -> D3D12_RESOURCE_DESC by
//    value (return buffer in rcx, `this` in rdx, the convention the title uses)
//   11 GetGPUVirtualAddress -> the address
#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "objects.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
__declspec(dllimport) void* VirtualAlloc(void*, size_t, rt::DWORD, rt::DWORD);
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

struct Resource {
    Object header;
    ResourceDesc desc;
    uint64_t address;
    uint32_t initial_state;
    uint32_t refs;
    VkBuffer vk_buffer; // null until first GPU use
    VkDeviceMemory vk_memory;
    uint64_t vk_offset; // offset of `address` inside the imported range
    bool owned;         // committed resource: the memory at `address` is this layer's
    bool title_heap;    // ... and came from the title's XMem allocation hook
};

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
    return hooks != nullptr && hooks->alloc != nullptr && hooks->free != nullptr ? hooks : nullptr;
}
constinit void* g_import_lock = nullptr;

uint32_t find_type(uint32_t bits) {
    const auto& m = vkb::get().memory;
    for (uint32_t i = 0; i < m.memoryTypeCount; ++i)
        if (bits & (1u << i))
            return i;
    return ~0u;
}

// Imports the resource's title memory. Caller holds g_import_lock.
bool import_backing(Resource* r) {
    const auto& b = vkb::get();
    if (!b.external_memory_host || r->desc.dimension != 1 || r->desc.width == 0)
        return false;
    const uint64_t align = b.host_pointer_alignment == 0 ? 4096 : b.host_pointer_alignment;
    const uint64_t start = r->address & ~(align - 1);
    const uint64_t end = (r->address + r->desc.width + align - 1) & ~(align - 1);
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
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (b.create_buffer(b.device, &bci, nullptr, &buffer) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req{};
    b.buffer_memory_requirements(b.device, buffer, &req);
    const uint32_t type = find_type(req.memoryTypeBits & hp.memoryTypeBits);
    VkImportMemoryHostPointerInfoEXT imp{};
    imp.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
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
    r->vk_buffer = buffer;
    r->vk_memory = memory;
    r->vk_offset = r->address - start;
    Line()
        .str("d3d12_xs.dll: resource memory imported")
        .kv("at", start)
        .kv("bytes", end - start)
        .kv("type", type)
        .emit();
    return true;
}

uint32_t resource_add_ref(Resource* r) {
    return __atomic_add_fetch(&r->refs, 1, __ATOMIC_RELAXED);
}

uint32_t resource_release(Resource* r) {
    const uint32_t left = __atomic_sub_fetch(&r->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        const auto& b = vkb::get();
        if (r->vk_buffer != VK_NULL_HANDLE) {
            b.destroy_buffer(b.device, r->vk_buffer, nullptr);
            b.free_memory(b.device, r->vk_memory, nullptr); // the title memory stays the title's
        }
        if (r->owned && r->title_heap)
            title_hooks()->free(reinterpret_cast<void*>(r->address), kCommittedAttributes);
        else if (r->owned)
            VirtualFree(reinterpret_cast<void*>(r->address), 0, 0x8000 /* MEM_RELEASE */);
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

HRESULT create_placed_resource_at(uint64_t address, const ResourceDesc* desc,
                                  uint32_t initial_state, const void* clear_value, const void* riid,
                                  void** out) {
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
    if (desc == nullptr || address == 0)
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
                  VK_NULL_HANDLE,
                  0,
                  false,
                  false};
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
    const HRESULT hr = create_placed_resource_at(reinterpret_cast<uint64_t>(memory), desc,
                                                 initial_state, clear_value, riid, &resource);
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
