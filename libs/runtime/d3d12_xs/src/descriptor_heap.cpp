// ID3D12DescriptorHeap. On the console the heap is memory the title writes AMD hardware
// descriptors into (32 bytes for views, 16 for samplers; see GetDescriptorHandleIncrementSize).
// The console descriptor-heap desc is larger than the public one: after Type, NumDescriptors,
// Flags and NodeMask come the address of memory the title already owns and its size (seen at
// exe+0x1cf32d0: the title keeps them at desc+0x10/+0x18, and asserts that the heap start equals
// that address). With an address, the heap is that memory; without one, the heap owns zeroed
// memory of NumDescriptors * increment bytes. CPU and GPU handles are both the address (unified
// memory, as the title expects).
//
// Descriptors (ADR-0001): every heap also has a canonical table, one CanonicalDescriptor per
// slot (objects.hpp), filled by the view-creation calls (views.cpp), and live heaps are
// registered so a CPU handle can be mapped back to its heap and slot (heap_locate). The table is
// committed virtual memory: the host only backs the pages a write touches. Host (Vulkan)
// buffer descriptors are snapshotted into Vulkan descriptor sets at Dispatch. Guest AMD
// descriptor bytes written directly by a title still need an independently validated decoder.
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
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
__declspec(dllimport) void AcquireSRWLockShared(void*);
__declspec(dllimport) void ReleaseSRWLockShared(void*);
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
    uint32_t increment;
    CanonicalDescriptor* canonical; // desc.count entries
};

// Live heaps, for heap_locate. The title creates a handful of heaps, so a short array suffices;
// creating more than kMaxHeaps live heaps stops with a diagnostic.
constexpr uint32_t kMaxHeaps = 256;
constinit DescriptorHeap* g_heaps[kMaxHeaps] = {};
constinit void* g_heaps_lock = nullptr;

void register_heap(DescriptorHeap* h) {
    AcquireSRWLockExclusive(&g_heaps_lock);
    for (auto& slot : g_heaps)
        if (slot == nullptr) {
            slot = h;
            ReleaseSRWLockExclusive(&g_heaps_lock);
            return;
        }
    ReleaseSRWLockExclusive(&g_heaps_lock);
    rt::stub("d3d12_xs.dll", "ID3D12Device::CreateDescriptorHeap(more than 256 live heaps)",
             __builtin_return_address(0), reinterpret_cast<uint64_t>(h), 0, 0, 0);
}

void unregister_heap(DescriptorHeap* h) {
    AcquireSRWLockExclusive(&g_heaps_lock);
    for (auto& slot : g_heaps)
        if (slot == h)
            slot = nullptr;
    ReleaseSRWLockExclusive(&g_heaps_lock);
}

uint32_t heap_add_ref(DescriptorHeap* h) {
    return __atomic_add_fetch(&h->refs, 1, __ATOMIC_RELAXED);
}

uint32_t heap_release(DescriptorHeap* h) {
    const uint32_t left = __atomic_sub_fetch(&h->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        unregister_heap(h);
        VirtualFree(h->canonical, 0, 0x8000 /* MEM_RELEASE */);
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

// Slot 8, GetDesc: D3D12_DESCRIPTOR_HEAP_DESC by value. Which register holds the return buffer
// is not yet confirmed at a title call site (the title calls ID3D12Resource::GetDesc with `this`
// first and the device's by-value methods with the buffer first), so the heap is found by its
// vtable and the order is logged once. It never writes into the heap object.
HeapDesc* heap_get_desc(void* a, void* b) {
    auto is_heap = [](const void* p) {
        return p != nullptr && *static_cast<void* const*>(p) == static_cast<const void*>(g_vt_heap);
    };
    const bool this_first = is_heap(a);
    if (!this_first && !is_heap(b))
        rt::stub("d3d12_xs.dll", "ID3D12DescriptorHeap::GetDesc (no heap among the arguments)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(a),
                 reinterpret_cast<uint64_t>(b), 0, 0);
    auto* h = static_cast<DescriptorHeap*>(this_first ? a : b);
    auto* ret = static_cast<HeapDesc*>(this_first ? b : a);
    static constinit uint32_t logged = 0;
    if (__atomic_exchange_n(&logged, 1, __ATOMIC_RELAXED) == 0)
        Line()
            .str("d3d12_xs.dll: ID3D12DescriptorHeap::GetDesc called with ")
            .str(this_first ? "(this, return buffer)" : "(return buffer, this)")
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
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

bool heap_locate(uint64_t cpu_handle, HeapSlot* out) {
    bool found = false;
    AcquireSRWLockShared(&g_heaps_lock);
    for (DescriptorHeap* h : g_heaps) {
        if (h == nullptr)
            continue;
        const uint64_t base = reinterpret_cast<uint64_t>(h->memory);
        if (cpu_handle < base || cpu_handle - base >= h->bytes)
            continue;
        const uint64_t offset = cpu_handle - base;
        if (offset % h->increment != 0)
            break;
        const auto index = static_cast<uint32_t>(offset / h->increment);
        *out = HeapSlot{h->memory + offset, h->canonical + index, index, h->desc.type,
                        h->increment};
        found = true;
        break;
    }
    ReleaseSRWLockShared(&g_heaps_lock);
    return found;
}

bool heap_read(uint64_t address, uint32_t* out) {
    bool found = false;
    AcquireSRWLockShared(&g_heaps_lock);
    for (DescriptorHeap* h : g_heaps) {
        if (h == nullptr)
            continue;
        const uint64_t base = reinterpret_cast<uint64_t>(h->memory);
        if (address < base || address - base > h->bytes - 4 || h->bytes < 4 || (address & 3) != 0)
            continue;
        __builtin_memcpy(out, h->memory + (address - base), 4);
        found = true;
        break;
    }
    ReleaseSRWLockShared(&g_heaps_lock);
    return found;
}

bool heap_snapshot(const void* heap, uint64_t handle, CanonicalDescriptor* out) {
    bool found = false;
    AcquireSRWLockShared(&g_heaps_lock);
    for (DescriptorHeap* h : g_heaps) {
        if (h != heap || !h || h->desc.type != 0 || !(h->desc.flags & 1))
            continue;
        const uint64_t start = reinterpret_cast<uint64_t>(h->memory);
        if (handle >= start && handle - start < h->bytes && (handle - start) % h->increment == 0) {
            *out = h->canonical[(handle - start) / h->increment];
            found = true;
        }
        break;
    }
    ReleaseSRWLockShared(&g_heaps_lock);
    return found;
}

void heap_setup() {
    init_vtable(g_vt_heap, "ID3D12DescriptorHeap");
    g_vt_heap[6] = reinterpret_cast<void*>(&object_set_name);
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
    // The address field is only meaningful for shader-visible heaps: every title-memory heap seen
    // so far has flags 1, and a non-shader-visible one (flags 0) came with 0xb there (boot
    // sig41), i.e. uninitialized. Such values, and misaligned ones, are ignored (logged) and the
    // heap allocates its own memory.
    const bool usable_address = x.address != 0 && (desc.flags & 1) != 0 && (x.address & 63) == 0;
    if (x.address != 0 && !usable_address)
        Line()
            .str("d3d12_xs.dll: descriptor heap address field ignored")
            .kv("address", x.address)
            .kv("flags", desc.flags)
            .kv("type", desc.type)
            .emit();
    const bool owned = !usable_address;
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
    const uint64_t canonical_bytes = static_cast<uint64_t>(desc.count) * sizeof(CanonicalDescriptor);
    auto* canonical = static_cast<CanonicalDescriptor*>(
        VirtualAlloc(nullptr, canonical_bytes, 0x3000 /* MEM_COMMIT | MEM_RESERVE */, 0x04));
    auto* h = static_cast<DescriptorHeap*>(HeapAlloc(GetProcessHeap(), 0, sizeof(DescriptorHeap)));
    if (h == nullptr || canonical == nullptr) {
        if (owned)
            VirtualFree(mem, 0, 0x8000);
        if (canonical != nullptr)
            VirtualFree(canonical, 0, 0x8000);
        if (h != nullptr)
            HeapFree(GetProcessHeap(), 0, h);
        return kOutOfMemory;
    }
    *h = DescriptorHeap{{g_vt_heap, "d3d12_xs.dll", "ID3D12DescriptorHeap", &kHeapIid},
                        desc,
                        mem,
                        bytes,
                        owned,
                        1,
                        increment,
                        canonical};
    register_heap(h);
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
            .kv("canonical_bytes", canonical_bytes)
            .str(owned ? " (allocated)" : " (title memory)")
            .emit();
    *out = h;
    return kOk;
}

bool heap_info(const void* heap, uint32_t* type, uint32_t* count, uint32_t* flags) {
    const auto* h = static_cast<const DescriptorHeap*>(heap);
    if (h == nullptr || h->header.magic != rt::com::kObjectMagic || h->header.vtable != g_vt_heap)
        return false;
    *type = h->desc.type;
    *count = h->desc.count;
    *flags = h->desc.flags;
    return true;
}

uint64_t heap_base(const void* heap) {
    const auto* h = static_cast<const DescriptorHeap*>(heap);
    if (h == nullptr || h->header.magic != rt::com::kObjectMagic || h->header.vtable != g_vt_heap)
        return 0;
    return reinterpret_cast<uint64_t>(h->memory);
}

} // namespace d3d
