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
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}

namespace d3d {
namespace {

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
        b.destroy_command_pool(b.device, a->pool, nullptr);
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
    const VkResult r = b.reset_command_pool(b.device, a->pool, 0);
    return r == VK_SUCCESS ? kOk : kFail;
}

} // namespace

void allocator_setup() {
    init_vtable(g_vt_allocator);
    g_vt_allocator[1] = reinterpret_cast<void*>(&allocator_add_ref);
    g_vt_allocator[2] = reinterpret_cast<void*>(&allocator_release);
    g_vt_allocator[7] = reinterpret_cast<void*>(&allocator_get_device);
    g_vt_allocator[8] = reinterpret_cast<void*>(&allocator_reset);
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
    *a = CommandAllocator{
        {g_vt_allocator, "d3d12_xs.dll", "ID3D12CommandAllocator", &kAllocatorIid}, type, pool, 1};
    *out = a;
    return kOk;
}

} // namespace d3d
