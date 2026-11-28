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
#include <rt/va_table.hpp>

#include "objects.hpp"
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
    uint64_t import_start, import_bytes, import_device; // the imported guest range
    bool in_table;                                      // ... entered in g_va (64 KiB pages)
    // Device image backing of a texture (images section below); null until first requested.
    VkImage vk_image;
    VkDeviceMemory vk_image_memory;
    VkFormat vk_format;
    uint8_t image_state; // 0 not tried, 1 ready, 2 unsupported
};

// ---- Guest GPU virtual addresses (rt/va_table.hpp) ----------------------------------------
//
// Every import of guest memory is a whole number of 64 KiB pages (the range rounded out; guest
// GPU memory comes from 64 KiB-granular allocations) and is entered in g_va, so a guest address
// translates to the device address of the import that holds it. Imports of the same guest page
// may overlap (two resources in one page); releasing one keeps the pages another live import
// shows (unmap_if, then the overlapping live imports are entered again).
// The table storage is a host-visible coherent buffer with a device address: the CPU writes it,
// shaders read it (va_table_device_address()). 256 level-2 pages cover 256 GiB of guest VA.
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

// Enters the live imports overlapping [start, end) into g_va again (after a release cleared the
// pages it owned). Caller holds g_import_lock.
void remap_overlapping(uint64_t start, uint64_t end) {
    for (Resource* o : g_live) {
        if (o == nullptr || !o->in_table)
            continue;
        const uint64_t os = o->import_start, oe = o->import_start + o->import_bytes;
        const uint64_t s = os > start ? os : start, e = oe < end ? oe : end;
        if (s < e)
            g_va.map(s, e - s, o->import_device + (s - os));
    }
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
    for (uint64_t at = start; at < end;) {
        MemoryInfo info{};
        if (VirtualQuery(reinterpret_cast<const void*>(at), &info, sizeof info) == 0)
            return false;
        constexpr uint32_t kCommit = 0x1000, kNoAccess = 0x01, kGuard = 0x100;
        if (info.state != kCommit || (info.protect & (kNoAccess | kGuard)) != 0 ||
            info.protect == 0)
            return false;
        const uint64_t next = reinterpret_cast<uint64_t>(info.base) + info.region_size;
        if (next <= at)
            return false;
        at = next;
    }
    return true;
}

bool import_range(Resource* r, uint64_t align) {
    const auto& b = vkb::get();
    const uint64_t start = r->address & ~(align - 1);
    const uint64_t end = (r->address + r->desc.width + align - 1) & ~(align - 1);
    if (!range_committed(start, end)) {
        static constinit uint64_t skipped = 0;
        if (rt::should_log(rt::bump(&skipped), 16))
            Line()
                .str("d3d12_xs.dll: import range reaches uncommitted memory, not tried")
                .kv("at", start)
                .kv("bytes", end - start)
                .emit();
        return false;
    }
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
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                (b.buffer_device_address ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0);
    VkBuffer buffer = VK_NULL_HANDLE;
    if (b.create_buffer(b.device, &bci, nullptr, &buffer) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req{};
    b.buffer_memory_requirements(b.device, buffer, &req);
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
    r->vk_buffer = buffer;
    r->vk_memory = memory;
    r->vk_offset = r->address - start;
    bool in_table = false;
    if (b.buffer_device_address) {
        VkBufferDeviceAddressInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        ai.buffer = buffer;
        r->import_start = start;
        r->import_bytes = end - start;
        r->import_device = b.buffer_device_address_of(b.device, &ai);
        in_table = va_ready() && ((start | end) & (kVaPage - 1)) == 0 &&
                   g_va.map(start, end - start, r->import_device);
        r->in_table = in_table;
    }
    static constinit uint64_t imports = 0;
    if (rt::should_log(rt::bump(&imports), 32) || !in_table)
        Line()
            .str("d3d12_xs.dll: resource memory imported")
            .kv("at", start)
            .kv("bytes", end - start)
            .kv("type", type)
            .kv("device", r->import_device)
            .str(in_table ? "" : " (NOT in the VA table)")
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
        AcquireSRWLockExclusive(&g_import_lock);
        live_remove(r);
        if (r->in_table) {
            g_va.unmap_if(r->import_start, r->import_bytes, r->import_device);
            remap_overlapping(r->import_start, r->import_start + r->import_bytes);
        }
        ReleaseSRWLockExclusive(&g_import_lock);
        if (r->vk_image != VK_NULL_HANDLE) {
            // ASSUMPTION: the title does not release a render target while the GPU still uses
            // it (D3D12 requires the same); deferred destruction is not implemented yet.
            b.destroy_image(b.device, r->vk_image, nullptr);
            b.free_memory(b.device, r->vk_image_memory, nullptr);
        }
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

bool va_to_device(uint64_t va, uint64_t bytes, uint64_t* device) {
    AcquireSRWLockExclusive(&g_import_lock);
    bool ok = false;
    if (va_ready()) {
        if (g_va.translate(va) == 0) // not imported yet: the live buffer resource that holds it
            for (Resource* r : g_live)
                if (r != nullptr && r->vk_buffer == VK_NULL_HANDLE && va >= r->address &&
                    va - r->address < r->desc.width)
                    import_backing(r);
        ok = g_va.contiguous(va, bytes);
        if (ok)
            *device = g_va.translate(va);
        // Imports outside the table (host-aligned fallback) still serve whole ranges they hold.
        for (Resource* r : g_live)
            if (!ok && r != nullptr && r->import_bytes != 0 && va >= r->import_start &&
                va + bytes <= r->import_start + r->import_bytes) {
                *device = r->import_device + (va - r->import_start);
                ok = true;
            }
    }
    ReleaseSRWLockExclusive(&g_import_lock);
    return ok;
}

bool va_to_buffer(uint64_t va, uint64_t bytes, VkBuffer* buffer, uint64_t* offset) {
    AcquireSRWLockExclusive(&g_import_lock);
    bool ok = false;
    for (Resource* r : g_live) // import on demand, as va_to_device
        if (r != nullptr && r->vk_buffer == VK_NULL_HANDLE && va >= r->address &&
            va - r->address < r->desc.width)
            import_backing(r);
    for (Resource* r : g_live)
        if (!ok && r != nullptr && r->vk_buffer != VK_NULL_HANDLE && r->import_bytes != 0 &&
            va >= r->import_start && va + bytes <= r->import_start + r->import_bytes) {
            *buffer = r->vk_buffer;
            *offset = va - r->import_start;
            ok = true;
        }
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

// ---- Images ------------------------------------------------------------------------------------

namespace {

constinit void* g_image_lock = nullptr;
constinit VkCommandPool g_oneshot_pool = VK_NULL_HANDLE;

VkFormat vk_format_of(uint32_t dxgi) {
    switch (dxgi) {
    case 2:  return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 10: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 16: return VK_FORMAT_R32G32_SFLOAT;
    case 24: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 26: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 27:
    case 28: return VK_FORMAT_R8G8B8A8_UNORM;
    case 29: return VK_FORMAT_R8G8B8A8_SRGB;
    case 41: return VK_FORMAT_R32_SFLOAT;
    case 54: return VK_FORMAT_R16_SFLOAT;
    case 61: return VK_FORMAT_R8_UNORM;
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

void barrier_to_general(VkCommandBuffer cb, VkImage image) {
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
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0,
                           VK_REMAINING_ARRAY_LAYERS};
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
    if ((r->desc.flags & 0x1) != 0) // ALLOW_RENDER_TARGET
        ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if ((r->desc.flags & 0x4) != 0) // ALLOW_UNORDERED_ACCESS
        ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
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
        vr = one_shot([&](VkCommandBuffer cb) { barrier_to_general(cb, image); });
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
                  false,
                  0,
                  0,
                  0,
                  false,
                  VK_NULL_HANDLE,
                  VK_NULL_HANDLE,
                  VK_FORMAT_UNDEFINED,
                  0};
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
