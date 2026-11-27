// ID3D12DescriptorHeap. On the console the heap is memory the title writes AMD hardware
// descriptors into (32 bytes for views, 16 for samplers; see GetDescriptorHandleIncrementSize).
// The console descriptor-heap desc is larger than the public one: after Type, NumDescriptors,
// Flags and NodeMask come the address of memory the title already owns and its size (seen at
// exe+0x1cf32d0: the title keeps them at desc+0x10/+0x18, and asserts that the heap start equals
// that address). With an address, the heap is that memory; without one, the heap owns zeroed
// memory of NumDescriptors * increment bytes. CPU and GPU handles are both the address (unified
// memory, as the title expects).
//
// Status: memory and handles only. Translating what the title writes into Vulkan descriptors
// (once per write) is the descriptor work still to do; nothing reads these bytes yet.
//
// Slots (public; IUnknown 0-2, ID3D12Object 3-6, ID3D12DeviceChild 7):
//    7 GetDevice   8 GetDesc -> D3D12_DESCRIPTOR_HEAP_DESC by value (16 bytes: return buffer in
//    rcx, `this` in rdx)
//    9 GetCPUDescriptorHandleForHeapStart -> D3D12_CPU_DESCRIPTOR_HANDLE (8 bytes: in rax, `this`
//      in rcx; seen at exe+0x1cf3358)
//   10 GetGPUDescriptorHandleForHeapStart -> D3D12_GPU_DESCRIPTOR_HANDLE (8 bytes: in rax)
// The title's struct returns follow C rules: up to 8 bytes in rax, larger ones through a
// hidden pointer in rcx placed before `this`.
#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "objects.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void* VirtualAlloc(void*, size_t, rt::DWORD, rt::DWORD);
__declspec(dllimport) rt::BOOL VirtualFree(void*, size_t, rt::DWORD);
}

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

constexpr rt::Guid kHeapIid = rt::guid("8efb471d-616c-4f49-90f7-127bb763fa51");

struct HeapDesc {
    uint32_t type, count, flags, node_mask;
};
// What the title passes (console layout).
struct HeapDescX {
    HeapDesc base;
    uint64_t address; // 0: the heap allocates
    uint64_t size;
};

constinit void* g_vt_heap[kSlots] = {};

struct DescriptorHeap {
    Object header;
    HeapDesc desc;
    uint8_t* memory;
    uint64_t bytes;
    bool owned; // memory allocated here (else the title's)
    uint32_t refs;
};

uint32_t heap_add_ref(DescriptorHeap* h) {
    return __atomic_add_fetch(&h->refs, 1, __ATOMIC_RELAXED);
}

uint32_t heap_release(DescriptorHeap* h) {
    const uint32_t left = __atomic_sub_fetch(&h->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        if (h->owned)
            VirtualFree(h->memory, 0, 0x8000 /* MEM_RELEASE */);
        HeapFree(GetProcessHeap(), 0, h);
    }
    return left;
}

HRESULT heap_get_device(DescriptorHeap*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

HeapDesc* heap_get_desc(HeapDesc* ret, DescriptorHeap* h) {
    *ret = h->desc;
    return ret;
}

uint64_t heap_cpu_start(DescriptorHeap* h) {
    return reinterpret_cast<uint64_t>(h->memory);
}

uint64_t heap_gpu_start(DescriptorHeap* h) {
    return reinterpret_cast<uint64_t>(h->memory);
}

} // namespace

void heap_setup() {
    init_vtable(g_vt_heap);
    g_vt_heap[1] = reinterpret_cast<void*>(&heap_add_ref);
    g_vt_heap[2] = reinterpret_cast<void*>(&heap_release);
    g_vt_heap[7] = reinterpret_cast<void*>(&heap_get_device);
    g_vt_heap[8] = reinterpret_cast<void*>(&heap_get_desc);
    g_vt_heap[9] = reinterpret_cast<void*>(&heap_cpu_start);
    g_vt_heap[10] = reinterpret_cast<void*>(&heap_gpu_start);
}

HRESULT create_descriptor_heap(const void* desc_in, uint32_t increment, const void* riid,
                               void** out) {
    void* caller = __builtin_return_address(0);
    if (out == nullptr || desc_in == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kHeapIid)) {
        Line()
            .str("d3d12_xs.dll: CreateDescriptorHeap riid=")
            .guid(riid)
            .str(" unknown, stopping")
            .emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateDescriptorHeap(unknown riid)", caller,
                 reinterpret_cast<uint64_t>(desc_in), reinterpret_cast<uint64_t>(riid),
                 reinterpret_cast<uint64_t>(out), 0);
    }
    const HeapDescX x = *static_cast<const HeapDescX*>(desc_in);
    const HeapDesc desc = x.base;
    const uint64_t bytes = static_cast<uint64_t>(desc.count) * increment;
    if (desc.count == 0 || bytes == 0)
        return kInvalidArg;
    const bool owned = x.address == 0;
    if (!owned && x.size != 0 && x.size < bytes) {
        Line()
            .str("d3d12_xs.dll: descriptor heap memory smaller than its descriptors")
            .kv("size", x.size)
            .kv("needed", bytes)
            .emit();
        return kInvalidArg;
    }
    auto* mem = owned ? static_cast<uint8_t*>(VirtualAlloc(nullptr, bytes, 0x3000, 0x04))
                      : reinterpret_cast<uint8_t*>(x.address);
    if (mem == nullptr)
        return kOutOfMemory;
    auto* h = static_cast<DescriptorHeap*>(HeapAlloc(GetProcessHeap(), 0, sizeof(DescriptorHeap)));
    if (h == nullptr) {
        if (owned)
            VirtualFree(mem, 0, 0x8000);
        return kOutOfMemory;
    }
    *h = DescriptorHeap{
        {g_vt_heap, "d3d12_xs.dll", "ID3D12DescriptorHeap", &kHeapIid}, desc, mem, bytes, owned, 1};
    static constinit uint64_t created = 0;
    if (rt::should_log(rt::bump(&created), 64))
        Line()
            .str("d3d12_xs.dll: descriptor heap")
            .kv("heap", reinterpret_cast<uint64_t>(h))
            .kv("type", desc.type)
            .kv("count", desc.count)
            .kv("flags", desc.flags)
            .kv("bytes", bytes)
            .kv("at", reinterpret_cast<uint64_t>(mem))
            .str(owned ? " (allocated)" : " (title memory)")
            .emit();
    *out = h;
    return kOk;
}

} // namespace d3d
