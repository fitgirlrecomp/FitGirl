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
#include "recording.hpp"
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
    VkCommandBufferSubmitInfo cbs[2 * kMaxLists]; // each list may need a prologue
    Recording* ownership[kMaxLists];
    if (count > kMaxLists)
        rt::stub("d3d12_xs.dll", "ID3D12CommandQueue::ExecuteCommandLists(more than 256 lists)",
                 __builtin_return_address(0), count, 0, 0, 0);
    uint32_t total = 0;
    for (uint32_t i = 0; i < count; ++i) {
        CommandList* l = lists[i];
        if (l == nullptr || l->meta.magic != kObjectMagic || l->recording)
            rt::stub("d3d12_xs.dll",
                     "ID3D12CommandQueue::ExecuteCommandLists(open or foreign list)",
                     __builtin_return_address(0), i, reinterpret_cast<uint64_t>(l), 0, 0);
        ownership[i] = l->ownership;
        if (const VkCommandBuffer prologue = rdna_refresh_descriptors(l)) {
            cbs[total] = VkCommandBufferSubmitInfo{};
            cbs[total].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
            cbs[total++].commandBuffer = prologue;
        }
        cbs[total] = VkCommandBufferSubmitInfo{};
        cbs[total].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        cbs[total++].commandBuffer = l->cb;
    }
    VkSubmitInfo2 si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    si.commandBufferInfoCount = total;
    si.pCommandBufferInfos = cbs;
    stats::add(stats::kQueueSubmits);
    const VkResult r = submit_recordings(si, ownership, count);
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
    uint64_t serial = 0;
    const VkResult r = submit_recordings(si, nullptr, 0, fence, &serial);
    if (signal && r == VK_SUCCESS)
        fence_track_submission(fence, value, serial);
    return r == VK_SUCCESS ? kOk : kFail;
}

HRESULT queue_signal(Object* self, void* fence, uint64_t value) {
    return semaphore_op(self, 14, fence, value, true);
}

HRESULT queue_wait(Object* self, void* fence, uint64_t value) {
    return semaphore_op(self, 15, fence, value, false);
}

// Console queue slot 18: GetTimestampFrequency(UINT64*) (public slot 16; ASSUMED from the title,
// exe+0x1424841a6: it passes a zeroed UINT64, keeps the value only on success and non-zero, and
// stores 1000.0f / value, milliseconds per tick). Ticks per second of the Vulkan queue's
// timestamps: 1e9 / timestampPeriod. Fails (E_FAIL, logged) when the device has no timestamps.
HRESULT queue_timestamp_frequency(Object* self, uint64_t* out) {
    (void)self;
    if (out == nullptr)
        return kInvalidArg;
    const auto& b = vkb::get();
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (b.timestamp_period <= 0.0f || b.timestamp_valid_bits == 0) {
        rt::Line()
            .str("d3d12_xs.dll: GetTimestampFrequency: the Vulkan queue has no timestamps")
            .emit();
        return kFail;
    }
    *out = static_cast<uint64_t>(1e9 / static_cast<double>(b.timestamp_period) + 0.5);
    if (rt::should_log(n, 16))
        rt::Line()
            .str("d3d12_xs.dll: GetTimestampFrequency #")
            .dec(n)
            .kv("ticks_per_second", *out)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
    return kOk;
}

// Queue slot 35 (count, lists, frame token, flags) = ExecuteCommandLists with a frame token.
// Evidence (boot 2026-11-28, exe+0x142482689): `lists` is the address of one 8-byte entry of a
// title table, and the entry the first call reached is one of our console command lists (a
// pointer into our heap carrying our magic); r9 is the value device slot 80 (type 0) wrote to
// the title's token global; the stack argument was 0. The token and flags are logged, not used
// (no frame pacing consumes them yet). Submission is the same as slot 10; a list that is open
// or foreign still stops through the slot diagnostic.
void execute_command_lists_x(Object* self, uint32_t count, CommandList* const* lists,
                             uint64_t token, uint32_t flags) {
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 16))
        Line()
            .str("d3d12_xs.dll: queue slot 35 ExecuteCommandLists(token)")
            .kv("count", count)
            .kv("token", token)
            .kv("flags", flags)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
    execute_command_lists(self, count, lists);
}

// Queue slot 32 (count, entries, extra) -> HRESULT, error-checked by the title (exe+0x1424824c1),
// after the frame's lists were executed. HYPOTHESIS: PresentX. Each of the `count` entries is
// 0x48 bytes: {u64 frame token, u32 1, pointer to a plane description, u32, pointer, pointer}.
// The plane description the first call reached holds the 3840 x 2160 (0xf00 x 0x870) render
// target resource (the one the barrier on list slot 146 transitions to RENDER_TARGET), scale
// (1.0, 1.0) and the same extent. There is no swapchain or window yet: this RECORDS the request
// and then presents the render target (presentation.cpp); `presents` counts requests,
// `presents_shown` what reached a swapchain.
HRESULT queue_present_x(Object* self, uint32_t count, const uint64_t* entries, const void* extra) {
    static constinit uint64_t calls = 0;
    stats::add(stats::kPresents);
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 16)) {
        Line l;
        l.str("d3d12_xs.dll: queue slot 32 PresentX? (recorded, no output)")
            .kv("count", count)
            .kv("extra", reinterpret_cast<uint64_t>(extra));
        if (entries != nullptr && count != 0) {
            l.kv("token", entries[0]).kv("plane_desc", entries[2]);
            const auto* plane = reinterpret_cast<const uint64_t*>(entries[2]);
            uint64_t address = 0;
            ResourceDesc desc{};
            if (plane != nullptr && resource_info(reinterpret_cast<const void*>(plane[0]), &address,
                                                  &desc))
                l.kv("res_address", address)
                    .kv("res_width", desc.width)
                    .kv("res_height", desc.height)
                    .kv("res_format", desc.format);
        }
        l.kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0))).emit();
    }
    // Frame output: the first presents are read back and written as PPM files (the GPU work
    // submitted so far is waited for), so a frame is observable without a window.
    if (n <= 3 && entries != nullptr && count != 0) {
        const auto* plane = reinterpret_cast<const uint64_t*>(entries[2]);
        if (plane != nullptr)
            resource_dump_ppm(reinterpret_cast<const void*>(plane[0]), "frame");
    }
    // Show the first plane's render target (the plane description starts with the resource).
    if (entries != nullptr && count != 0 && entries[2] != 0)
        present_render_target(
            reinterpret_cast<const void*>(*reinterpret_cast<const uint64_t*>(entries[2])));
    (void)self;
    return kOk;
}

// Queue slots 12, 16, 17: the console queue is the public interface shifted by two from the
// methods after CopyTileMappings (GetTimestampFrequency is public 16 and console 18, verified).
// Slot 16 is Signal(fence, value): the title passes one of our fence objects and values 1, 2,
// checks the HRESULT (exe+0x142482608). Slots 12 (ExecuteCommandLists) and 17 (Wait) follow from
// the same shift and are ASSUMED (the title has not called them yet). Slots 10, 14, 15 stay
// registered because the synthetic fixtures (tests/fixtures/runtime/d3d12_xs) use the public
// numbering; the title's own calls use the shifted ones.
HRESULT queue_signal_x(Object* self, void* fence, uint64_t value) {
    return semaphore_op(self, 16, fence, value, true);
}
HRESULT queue_wait_x(Object* self, void* fence, uint64_t value) {
    return semaphore_op(self, 17, fence, value, false);
}

} // namespace

void queue_setup(void** vt) {
    vt[18] = reinterpret_cast<void*>(&queue_timestamp_frequency);
    vt[10] = reinterpret_cast<void*>(&execute_command_lists);
    vt[14] = reinterpret_cast<void*>(&queue_signal);
    vt[15] = reinterpret_cast<void*>(&queue_wait);
    vt[35] = reinterpret_cast<void*>(&execute_command_lists_x);
    vt[32] = reinterpret_cast<void*>(&queue_present_x);
    vt[12] = reinterpret_cast<void*>(&execute_command_lists);
    vt[16] = reinterpret_cast<void*>(&queue_signal_x);
    vt[17] = reinterpret_cast<void*>(&queue_wait_x);
}

} // namespace d3d
