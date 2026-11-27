// ID3D12Resource for resources placed at an address the title owns (console slot 133).
//
// On the console CPU and GPU share memory, so the title allocates memory itself (xmem physical
// pages mapped at a virtual address), then creates a resource at that address. The resource is
// that memory: its GPU virtual address is the address, and Map returns it.
//
// Status: CPU-side object only. No Vulkan object backs it yet; the planned backing imports the
// title's own memory (VK_EXT_external_memory_host), so the GPU reads it without copies
// (docs/porte-pc/10-graficos-progresso.md). Any GPU use goes through command-list methods that
// are still diagnostic, so nothing pretends the GPU can see it.
//
// Slots (public ID3D12Resource; IUnknown 0-2, ID3D12Object 3-6, ID3D12DeviceChild 7):
//    7 GetDevice   8 Map(subresource, readRange, void** data) -> the address (+ nothing: the
//    whole resource is mapped)   9 Unmap: nothing to do   10 GetDesc -> D3D12_RESOURCE_DESC by
//    value (return buffer in rcx, `this` in rdx, the convention the title uses)
//   11 GetGPUVirtualAddress -> the address
#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "objects.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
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
};

uint32_t resource_add_ref(Resource* r) {
    return __atomic_add_fetch(&r->refs, 1, __ATOMIC_RELAXED);
}

uint32_t resource_release(Resource* r) {
    const uint32_t left = __atomic_sub_fetch(&r->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0)
        HeapFree(GetProcessHeap(), 0, r); // the memory is the title's; it frees it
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

void resource_setup() {
    init_vtable(g_vt_resource);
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
                  1};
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

} // namespace d3d
