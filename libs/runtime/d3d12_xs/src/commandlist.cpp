// Console graphics command list over a Vulkan command buffer (layout: objects.hpp).
//
// Slots implemented (public ID3D12GraphicsCommandList order where the title's calls confirm it):
//    1/2 AddRef/Release
//    7   GetDevice(riid, void**)
//    8   GetType() -> D3D12_COMMAND_LIST_TYPE
//    9   Close()            vkEndCommandBuffer (the title calls it right after creation)
//   10   Reset(allocator, pso)  takes a command buffer from the allocator (allocator.cpp keeps
//          them for reuse after its own Reset) and begins it; an initial pso stops (not yet)
//   15   CopyBufferRegion(dst, dstOffset, src, srcOffset, bytes)   slot ASSUMED from the public
//          order (the title has not called it yet); vkCmdCopyBuffer between the resources'
//          imported title memory
//  131/132 console pipeline syncs (0x418/0x420), arguments (u64, u64, u64, mask on the stack),
//          e.g. (0x700000, 0, 0, 0xffffffffff00) and (0xc3c0, 0x80020000, 0, 0xffffffffff00).
//          Hypothesis: cache flush / wait operations. Recorded as a full memory barrier
//          (all commands -> all commands), which over-synchronizes but cannot under-synchronize.
// Other slots are diagnostic. Inline packet writes never happen: the console area is zero
// (see objects.hpp), so the title calls methods such as slot 14 (Dispatch) instead.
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

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

// The interfaces the list answers, as the title asks for them: the console graphics command
// list and the public ID3D12GraphicsCommandList (its vtable is a prefix of the console one).
constexpr rt::Guid kListIid = rt::guid("c3827890-4024-474c-98cf-645b51dc4874");
constexpr rt::Guid kGraphicsListIid = rt::guid("5b160d0f-ac1b-4185-8ba8-b3ae42a5a455");
constexpr rt::Guid kCommandListIid = rt::guid("7116d91c-e7e4-47ce-b8c6-ec8168f437e5");

bool known_list_iid(const void* riid) {
    return riid != nullptr && (rt::same(riid, kListIid) || rt::same(riid, kGraphicsListIid) ||
                               rt::same(riid, kCommandListIid) || rt::same(riid, rt::kIUnknown));
}
constexpr HRESULT kFail = static_cast<HRESULT>(0x80004005);
constexpr rt::DWORD kHeapZeroMemory = 0x8;

constinit void* g_vt_list[kSlots] = {};

uint32_t list_add_ref(CommandList* l) {
    return __atomic_add_fetch(&l->refs, 1, __ATOMIC_RELAXED);
}

uint32_t list_release(CommandList* l) {
    const uint32_t left = __atomic_sub_fetch(&l->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        // The command buffer belongs to the allocator's pool and goes with it; a list released
        // while its work is in flight must not free it here.
        HeapFree(GetProcessHeap(), 0, l);
    }
    return left;
}

// The generic QueryInterface reads the object header at offset 8, which here is the console
// area: the list answers its own interface ids.
HRESULT list_query_interface(CommandList* l, const void* riid, void** out) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    const bool known = known_list_iid(riid);
    Line()
        .str("d3d12_xs.dll: command list QueryInterface iid=")
        .guid(riid)
        .str(known ? " -> self" : " -> E_NOINTERFACE")
        .emit();
    if (!known)
        return kNoInterface;
    list_add_ref(l);
    *out = l;
    return kOk;
}

HRESULT list_get_device(CommandList*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

uint32_t list_get_type(CommandList* l) {
    return l->type;
}

HRESULT list_close(CommandList* l) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 9, "Close", &calls, __builtin_return_address(0));
    if (!l->recording) {
        Line()
            .str("d3d12_xs.dll: Close on a closed list")
            .kv("list", reinterpret_cast<uint64_t>(l))
            .emit();
        return kFail;
    }
    const auto& b = vkb::get();
    stats::add(stats::kListsClosed);
    // Make the list's writes visible to the host once the queue's fence signals: the title
    // reads results through its own (imported) memory. Conservative, like the syncs.
    VkMemoryBarrier2 mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    b.cmd_pipeline_barrier2(l->cb, &dep);
    stats::add(stats::kFullBarriers);
    const VkResult r = b.end_command_buffer(l->cb);
    l->recording = false;
    if (r != VK_SUCCESS) {
        Line()
            .str("d3d12_xs.dll: vkEndCommandBuffer")
            .kv("VkResult", static_cast<uint32_t>(r))
            .emit();
        return kFail;
    }
    return kOk;
}

void full_barrier(CommandList* l) {
#ifndef D3D_FAULT_BARRIER_ON_CLOSED_LIST
    if (!l->recording)
        return;
#endif
    // (The fault build, a negative control for the validation-layer test only, records into a
    // closed command buffer: the layer must report it.)
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    stats::add(stats::kFullBarriers);
    vkb::get().cmd_pipeline_barrier(l->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0,
                                    nullptr);
}

void list_sync_131(CommandList* l, uint64_t a, uint64_t b, uint64_t c, uint64_t mask) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 131, "console sync (0x418) -> full barrier", &calls,
             __builtin_return_address(0), a, b, mask);
    (void)c;
    stats::add(stats::kConsoleSyncs);
    full_barrier(l);
}

void list_sync_132(CommandList* l, uint64_t a, uint64_t b, uint64_t c, uint64_t mask) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 132, "console sync (0x420) -> full barrier", &calls,
             __builtin_return_address(0), a, b, mask);
    (void)c;
    stats::add(stats::kConsoleSyncs);
    full_barrier(l);
}

bool begin(CommandList* l) {
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (vkb::get().begin_command_buffer(l->cb, &bi) != VK_SUCCESS)
        return false;
    l->recording = true;
    return true;
}

HRESULT list_reset(CommandList* l, CommandAllocator* allocator, void* pso) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 10, "Reset", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(allocator), reinterpret_cast<uint64_t>(pso));
    if (allocator == nullptr)
        return kInvalidArg;
    if (l->recording) {
        Line()
            .str("d3d12_xs.dll: Reset on a list still recording")
            .kv("list", reinterpret_cast<uint64_t>(l))
            .emit();
        return kFail;
    }
    if (pso != nullptr)
        rt::stub("d3d12_xs.dll", "ID3D12GraphicsCommandList::Reset(initial pipeline state)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(l),
                 reinterpret_cast<uint64_t>(allocator), reinterpret_cast<uint64_t>(pso), 0);
    const VkCommandBuffer cb = allocator_take(allocator);
    if (cb == VK_NULL_HANDLE)
        return kOutOfMemory;
    l->allocator = allocator;
    l->cb = cb;
    return begin(l) ? kOk : kFail;
}

void list_copy_buffer_region(CommandList* l, void* dst, uint64_t dst_offset, void* src,
                             uint64_t src_offset, uint64_t bytes) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 15, "CopyBufferRegion", &calls, __builtin_return_address(0), dst_offset,
             src_offset, bytes);
    VkBuffer vd{}, vs{};
    uint64_t od = 0, os = 0;
    if (!l->recording || !resource_vk_buffer(dst, &vd, &od) || !resource_vk_buffer(src, &vs, &os)) {
        Line()
            .str("d3d12_xs.dll: CopyBufferRegion not recorded (closed list or unbacked resource)")
            .kv("dst", reinterpret_cast<uint64_t>(dst))
            .kv("src", reinterpret_cast<uint64_t>(src))
            .emit();
        return;
    }
    VkBufferCopy c{os + src_offset, od + dst_offset, bytes};
    vkb::get().cmd_copy_buffer(l->cb, vs, vd, 1, &c);
}

} // namespace

void list_setup() {
    init_vtable(g_vt_list);
    g_vt_list[6] = reinterpret_cast<void*>(&object_set_name);
    g_vt_list[0] = reinterpret_cast<void*>(&list_query_interface);
    g_vt_list[1] = reinterpret_cast<void*>(&list_add_ref);
    g_vt_list[2] = reinterpret_cast<void*>(&list_release);
    g_vt_list[7] = reinterpret_cast<void*>(&list_get_device);
    g_vt_list[8] = reinterpret_cast<void*>(&list_get_type);
    g_vt_list[9] = reinterpret_cast<void*>(&list_close);
    g_vt_list[10] = reinterpret_cast<void*>(&list_reset);
    g_vt_list[15] = reinterpret_cast<void*>(&list_copy_buffer_region);
    g_vt_list[131] = reinterpret_cast<void*>(&list_sync_131);
    g_vt_list[132] = reinterpret_cast<void*>(&list_sync_132);
}

HRESULT create_command_list(const void* desc, CommandAllocator* allocator, void* pso,
                            const void* riid, void** out) {
    void* caller = __builtin_return_address(0);
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (!known_list_iid(riid) || rt::same(riid, rt::kIUnknown)) {
        Line()
            .str("d3d12_xs.dll: CreateCommandList riid=")
            .guid(riid)
            .str(" unknown, stopping")
            .emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateCommandList(console, unknown riid)", caller,
                 reinterpret_cast<uint64_t>(desc), reinterpret_cast<uint64_t>(allocator),
                 reinterpret_cast<uint64_t>(pso), reinterpret_cast<uint64_t>(riid));
    }
    if (allocator == nullptr || desc == nullptr)
        return kInvalidArg;
    if (pso != nullptr)
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateCommandList(initial pipeline state)", caller,
                 reinterpret_cast<uint64_t>(desc), reinterpret_cast<uint64_t>(allocator),
                 reinterpret_cast<uint64_t>(pso), 0);
    const auto* d = static_cast<const uint32_t*>(desc);
    const auto& b = vkb::get();
    VkCommandBuffer cb = allocator_take(allocator);
    if (cb == VK_NULL_HANDLE) {
        Line().str("d3d12_xs.dll: no command buffer from the allocator").emit();
        return kOutOfMemory;
    }
    VkResult r = VK_SUCCESS;
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    r = b.begin_command_buffer(cb, &bi);
    if (r != VK_SUCCESS)
        return kFail; // the buffer stays with the allocator
    auto* l = static_cast<CommandList*>(
        HeapAlloc(GetProcessHeap(), kHeapZeroMemory, sizeof(CommandList)));
    if (l == nullptr) {
        b.end_command_buffer(cb);

        return kOutOfMemory;
    }
    l->vtable = g_vt_list;
    l->meta = Object{g_vt_list, "d3d12_xs.dll", "console-command-list", &kListIid};
    l->allocator = allocator;
    l->cb = cb;
    l->type = allocator->type;
    l->refs = 1;
    l->recording = true;
    stats::add(stats::kListsCreated);
    static constinit uint64_t created = 0;
    if (rt::should_log(rt::bump(&created), 32))
        Line()
            .str("d3d12_xs.dll: command list created")
            .kv("list", reinterpret_cast<uint64_t>(l))
            .kv("type", l->type)
            .kv("desc0", d[0])
            .kv("desc1", d[1])
            .kv("desc2", d[2])
            .kv("desc3", d[3])
            .emit();
    *out = l;
    return kOk;
}

} // namespace d3d
