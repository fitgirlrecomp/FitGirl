// ID3D12CommandAllocator over a Vulkan command pool (one pool per allocator).
//
// Slots (public; IUnknown 0-2, ID3D12Object 3-6, ID3D12DeviceChild 7):
//    7 GetDevice(riid, void**)
//    8 Reset()   vkResetCommandPool. D3D12 requires that the GPU has finished with the
//                allocator's lists; the title's own fences guarantee it, as on D3D12.
// The pool is created with RESET_COMMAND_BUFFER so lists can also be reset one by one.
// Allocator types: 0 DIRECT, 2 COMPUTE, 3 COPY (all served by the one graphics+compute queue
// family for now); others stop with a diagnostic.
#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "objects.hpp"
#include "recording.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void* VirtualAlloc(void*, size_t, rt::DWORD, rt::DWORD);
__declspec(dllimport) rt::BOOL VirtualFree(void*, size_t, rt::DWORD);
}

namespace d3d {

// A block of committed read/write pages; chunks chain from the allocator, the newest first.
struct TransientChunk {
    TransientChunk* next;
    uint8_t* base;
    uint64_t bytes, used;
};

namespace {

void transient_free(CommandAllocator* a) {
    for (TransientChunk* c = a->transient; c != nullptr;) {
        TransientChunk* next = c->next;
        VirtualFree(c->base, 0, 0x8000 /* MEM_RELEASE */);
        HeapFree(GetProcessHeap(), 0, c);
        c = next;
    }
    a->transient = nullptr;
}


using namespace rt::com;
using rt::Line;

constexpr rt::Guid kAllocatorIid = rt::guid("6102dee4-af59-4b09-b999-b44d73f09b24");
constexpr HRESULT kFail = static_cast<HRESULT>(0x80004005);

constinit void* g_vt_allocator[kSlots] = {};

uint32_t allocator_add_ref(CommandAllocator* a) {
    return __atomic_add_fetch(&a->refs, 1, __ATOMIC_RELAXED);
}

uint32_t allocator_release(CommandAllocator* a) {
    const uint32_t left = __atomic_sub_fetch(&a->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        const auto& b = vkb::get();
        b.destroy_command_pool(b.device, a->pool, nullptr); // frees its command buffers too
        transient_free(a);
        if (a->buffers != nullptr)
            HeapFree(GetProcessHeap(), 0, a->buffers);
        HeapFree(GetProcessHeap(), 0, a);
    }
    return left;
}

HRESULT allocator_get_device(CommandAllocator*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

HRESULT allocator_reset(CommandAllocator* a) {
    static constinit uint64_t calls = 0;
    log_call(&a->header, 8, "Reset", &calls, __builtin_return_address(0));
    const auto& b = vkb::get();
    if (a->recording_count || allocator_busy(a))
        return kFail;
    const VkResult r = b.reset_command_pool(b.device, a->pool, 0);
    if (r == VK_SUCCESS) {
        ++a->generation;
        a->used = 0; // every buffer is back in the initial state and reusable
        for (TransientChunk* c = a->transient; c != nullptr; c = c->next)
            c->used = 0; // the GPU is done with the lists: their transient memory is reusable
    }
    return r == VK_SUCCESS ? kOk : kFail;
}

} // namespace

void* allocator_transient(CommandAllocator* a, uint64_t bytes, uint64_t align) {
    if (a == nullptr || bytes == 0 || align == 0 || (align & (align - 1)) != 0 || align > 0x10000 ||
        bytes > (256ull << 20))
        return nullptr;
    for (TransientChunk* c = a->transient; c != nullptr; c = c->next) {
        const uint64_t at = (c->used + align - 1) & ~(align - 1);
        if (at <= c->bytes && bytes <= c->bytes - at) {
            c->used = at + bytes;
            return c->base + at;
        }
    }
    constexpr uint64_t kChunk = 1ull << 20;
    const uint64_t size = bytes > kChunk ? (bytes + 0xffff) & ~0xffffull : kChunk;
    auto* c = static_cast<TransientChunk*>(HeapAlloc(GetProcessHeap(), 0, sizeof(TransientChunk)));
    if (c == nullptr)
        return nullptr;
    c->base = static_cast<uint8_t*>(VirtualAlloc(nullptr, size, 0x3000 /* COMMIT | RESERVE */, 0x04 /* RW */));
    if (c->base == nullptr) {
        HeapFree(GetProcessHeap(), 0, c);
        return nullptr;
    }
    c->bytes = size;
    c->used = bytes; // VirtualAlloc returns 64 KiB-aligned memory
    c->next = a->transient;
    a->transient = c;
    return c->base;
}

VkCommandBuffer allocator_take(CommandAllocator* a) {
    if (a->used < a->count)
        return a->buffers[a->used++];
    if (a->count == a->capacity) {
        const uint32_t cap = a->capacity == 0 ? 4 : a->capacity * 2;
        auto* grown = static_cast<VkCommandBuffer*>(
            HeapAlloc(GetProcessHeap(), 0, sizeof(VkCommandBuffer) * cap));
        if (grown == nullptr)
            return VK_NULL_HANDLE;
        for (uint32_t i = 0; i < a->count; ++i)
            grown[i] = a->buffers[i];
        if (a->buffers != nullptr)
            HeapFree(GetProcessHeap(), 0, a->buffers);
        a->buffers = grown;
        a->capacity = cap;
    }
    const auto& b = vkb::get();
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = a->pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (b.allocate_command_buffers(b.device, &ai, &cb) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    a->buffers[a->count++] = cb;
    a->used = a->count;
    return cb;
}

// Console allocator slot 9 (fn, context), return ignored by the title (exe+0x1401884fe). The
// function (exe+0x14555df10) allocates memory of a size (4th argument) and alignment (log2 in
// the 5th, or the value itself when >= 16) from the title's own heap for the context (7th
// argument), keeps it at context+0x12798 (freeing the previous block) and returns it: a supplier
// of command-buffer memory for the console's command allocator (ASSUMED from that code).
// Command lists here record into Vulkan command buffers, so the callback is recorded and never
// called; logged so a later dependency on it is visible.
void allocator_set_memory_callback(CommandAllocator* a, void* fn, void* context) {
    a->memory_callback = fn;
    a->memory_context = context;
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 16))
        Line()
            .str("d3d12_xs.dll: ID3D12CommandAllocator[9] memory callback recorded (not called)")
            .kv("allocator", reinterpret_cast<uint64_t>(a))
            .kv("fn", reinterpret_cast<uint64_t>(fn))
            .kv("context", reinterpret_cast<uint64_t>(context))
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
}

void allocator_setup() {
    init_vtable(g_vt_allocator, "ID3D12CommandAllocator");
    g_vt_allocator[6] = reinterpret_cast<void*>(&object_set_name);
    g_vt_allocator[1] = reinterpret_cast<void*>(&allocator_add_ref);
    g_vt_allocator[2] = reinterpret_cast<void*>(&allocator_release);
    g_vt_allocator[7] = reinterpret_cast<void*>(&allocator_get_device);
    g_vt_allocator[8] = reinterpret_cast<void*>(&allocator_reset);
    g_vt_allocator[9] = reinterpret_cast<void*>(&allocator_set_memory_callback);
}

HRESULT create_command_allocator(uint32_t type, const void* riid, void** out) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kAllocatorIid)) {
        Line()
            .str("d3d12_xs.dll: CreateCommandAllocator riid=")
            .guid(riid)
            .str(" unknown, stopping")
            .emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateCommandAllocator(unknown riid)",
                 __builtin_return_address(0), type, reinterpret_cast<uint64_t>(riid),
                 reinterpret_cast<uint64_t>(out), 0);
    }
    if (type != 0 && type != 2 && type != 3)
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateCommandAllocator(type)",
                 __builtin_return_address(0), type, 0, 0, 0);
    const auto& b = vkb::get();
    VkCommandPoolCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    ci.queueFamilyIndex = b.queue_family;
    VkCommandPool pool = VK_NULL_HANDLE;
    const VkResult r = b.create_command_pool(b.device, &ci, nullptr, &pool);
    if (r != VK_SUCCESS) {
        Line()
            .str("d3d12_xs.dll: vkCreateCommandPool")
            .kv("VkResult", static_cast<uint32_t>(r))
            .emit();
        return kOutOfMemory;
    }
    auto* a =
        static_cast<CommandAllocator*>(HeapAlloc(GetProcessHeap(), 0, sizeof(CommandAllocator)));
    if (a == nullptr) {
        b.destroy_command_pool(b.device, pool, nullptr);
        return kOutOfMemory;
    }
    *a = {};
    a->header = {g_vt_allocator, "d3d12_xs.dll", "ID3D12CommandAllocator", &kAllocatorIid};
    a->type = type;
    a->pool = pool;
    a->refs = 1;
    *out = a;
    return kOk;
}

} // namespace d3d
