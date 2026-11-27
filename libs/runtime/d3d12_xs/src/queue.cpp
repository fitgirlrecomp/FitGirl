// ID3D12CommandQueue submission (public slots; IUnknown 0-2, ID3D12Object 3-6, DeviceChild 7):
//   10 ExecuteCommandLists(count, lists)  one vkQueueSubmit2 with the lists' command buffers,
//                                         in order; a list that is not closed stops with a
//                                         diagnostic (D3D12 forbids it)
//   14 Signal(fence, value)               GPU-side signal: a submit that signals the fence's
//                                         timeline semaphore at `value` after earlier work
//   15 Wait(fence, value)                 GPU-side wait: a submit that waits for it
// All D3D12 queues share one VkQueue for now (vk_backend.cpp), so submission order across
// D3D12 queues is the order of the calls. That is stricter than D3D12, never looser.
#include <rt/diag.hpp>

#include "objects.hpp"
#include "stats.hpp"
#include "vk_backend.hpp"

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

constexpr HRESULT kFail = static_cast<HRESULT>(0x80004005);
constexpr unsigned kMaxLists = 256;

void execute_command_lists(Object* self, uint32_t count, CommandList* const* lists) {
    static constinit uint64_t calls = 0;
    log_call(self, 10, "ExecuteCommandLists", &calls, __builtin_return_address(0), count,
             reinterpret_cast<uint64_t>(lists));
    if (count == 0 || lists == nullptr)
        return;
    VkCommandBufferSubmitInfo cbs[kMaxLists];
    if (count > kMaxLists)
        rt::stub("d3d12_xs.dll", "ID3D12CommandQueue::ExecuteCommandLists(more than 256 lists)",
                 __builtin_return_address(0), count, 0, 0, 0);
    for (uint32_t i = 0; i < count; ++i) {
        CommandList* l = lists[i];
        if (l == nullptr || l->meta.magic != kObjectMagic || l->recording)
            rt::stub("d3d12_xs.dll",
                     "ID3D12CommandQueue::ExecuteCommandLists(open or foreign list)",
                     __builtin_return_address(0), i, reinterpret_cast<uint64_t>(l), 0, 0);
        cbs[i] = VkCommandBufferSubmitInfo{};
        cbs[i].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        cbs[i].commandBuffer = l->cb;
    }
    VkSubmitInfo2 si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    si.commandBufferInfoCount = count;
    si.pCommandBufferInfos = cbs;
    stats::add(stats::kQueueSubmits);
    const VkResult r = vkb::submit(&si, 1);
    if (r != VK_SUCCESS)
        Line()
            .str("d3d12_xs.dll: ExecuteCommandLists vkQueueSubmit2")
            .kv("VkResult", static_cast<uint32_t>(r))
            .emit();
}

HRESULT semaphore_op(Object* self, unsigned slot, void* fence, uint64_t value, bool signal) {
    static constinit uint64_t calls[2] = {};
    log_call(self, slot, signal ? "Signal (GPU)" : "Wait (GPU)", &calls[signal ? 0 : 1],
             __builtin_return_address(0), reinterpret_cast<uint64_t>(fence), value);
    const VkSemaphore sem = fence_semaphore(fence);
    if (sem == VK_NULL_HANDLE)
        return kInvalidArg;
    VkSemaphoreSubmitInfo ss{};
    ss.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    ss.semaphore = sem;
    ss.value = value;
    ss.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    if (signal) {
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &ss;
    } else {
        si.waitSemaphoreInfoCount = 1;
        si.pWaitSemaphoreInfos = &ss;
    }
    stats::add(stats::kQueueSubmits);
    const VkResult r = vkb::submit(&si, 1);
    return r == VK_SUCCESS ? kOk : kFail;
}

HRESULT queue_signal(Object* self, void* fence, uint64_t value) {
    return semaphore_op(self, 14, fence, value, true);
}

HRESULT queue_wait(Object* self, void* fence, uint64_t value) {
    return semaphore_op(self, 15, fence, value, false);
}

} // namespace

void queue_setup(void** vt) {
    vt[10] = reinterpret_cast<void*>(&execute_command_lists);
    vt[14] = reinterpret_cast<void*>(&queue_signal);
    vt[15] = reinterpret_cast<void*>(&queue_wait);
}

} // namespace d3d
