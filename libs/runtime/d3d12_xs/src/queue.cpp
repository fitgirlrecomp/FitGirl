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

extern "C" __declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
extern "C" __declspec(dllimport) void* GetProcessHeap();
extern "C" __declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
extern "C" __declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);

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
    if (count > kMaxLists)
        rt::stub("d3d12_xs.dll", "ID3D12CommandQueue::ExecuteCommandLists(more than 256 lists)",
                 __builtin_return_address(0), count, 0, 0, 0);
    // Runs on the title's submitting threads: up to 8 lists on the stack (about 0.6 KiB), more
    // from the heap. The former 19 KiB of fixed arrays sat on every submit's stack.
    constexpr uint32_t kInline = 8;
    VkCommandBufferSubmitInfo cbs_inline[2 * kInline];
    Recording* ownership_inline[kInline];
    VkCommandBufferSubmitInfo* cbs = cbs_inline;
    Recording** ownership = ownership_inline;
    void* heap_block = nullptr;
    if (count > kInline) {
        heap_block = HeapAlloc(GetProcessHeap(), 0, count * (2 * sizeof(VkCommandBufferSubmitInfo) + sizeof(Recording*)));
        if (heap_block == nullptr) {
            Line().str("d3d12_xs.dll: ExecuteCommandLists: out of memory for the submit").kv("lists", count).emit();
            return;
        }
        cbs = static_cast<VkCommandBufferSubmitInfo*>(heap_block);
        ownership = reinterpret_cast<Recording**>(cbs + 2 * count);
    }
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
    if (heap_block != nullptr)
        HeapFree(GetProcessHeap(), 0, heap_block);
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
    if (!signal) {
        uint64_t gpu = 0, now = 0;
        if (!fence_value_promised(fence, value, &gpu, &now)) {
            static constinit uint64_t early = 0;
            if (rt::should_log(rt::bump(&early), 16))
                rt::Line().str("d3d12_xs.dll: GPU Wait before any Signal of that value")
                    .kv("fence", reinterpret_cast<uint64_t>(fence)).kv("value", value)
                    .kv("gpu_signaled", gpu).kv("now", now)
                    .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0))).emit();
        }
    }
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
    // D3D12XS_FRAME_DUMP_EVERY=N (diagnostic): every Nth present is read back too.
    static constinit uint32_t every = 0xffffffffu;
    if (every == 0xffffffffu) {
        char v[12] = {};
        const rt::DWORD len = GetEnvironmentVariableA("D3D12XS_FRAME_DUMP_EVERY", v, sizeof v);
        uint32_t e = 0;
        for (rt::DWORD i = 0; i < len && v[i] >= '0' && v[i] <= '9'; ++i)
            e = e * 10 + static_cast<uint32_t>(v[i] - '0');
        every = e;
    }
    if ((n <= 3 || (every != 0 && n % every == 0)) && entries != nullptr && count != 0) {
        const auto* plane = reinterpret_cast<const uint64_t*>(entries[2]);
        if (plane != nullptr)
            resource_dump_ppm(reinterpret_cast<const void*>(plane[0]), "frame");
        if (every != 0 && n % every == 0) { // not at presents 1-3: the boot frames are near the
                                            // title's watchdog (rdna_draw.cpp, target dumps)
            stats::print_summary(); // runs ended by a timeout never reach the detach summary
            rdna_trace_dump(plane != nullptr ? reinterpret_cast<const void*>(plane[0]) : nullptr);
            srv_census_dump();
        }
    }
    // D3D12XS_CENSUS_EVERY=N (diagnostic): the SRV census every Nth present, without a readback.
    static constinit uint32_t census_every = 0xffffffffu;
    if (census_every == 0xffffffffu) {
        char v[12] = {};
        const rt::DWORD len = GetEnvironmentVariableA("D3D12XS_CENSUS_EVERY", v, sizeof v);
        uint32_t e = 0;
        for (rt::DWORD i = 0; i < len && v[i] >= '0' && v[i] <= '9'; ++i)
            e = e * 10 + static_cast<uint32_t>(v[i] - '0');
        census_every = e;
    }
    if (census_every != 0 && n % census_every == 0)
        srv_census_dump();
    note_present();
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

// Console slot 31 (boot s12, exe+0x140f2cc7f): (count, entries, pool, a, 0), made by the title
// next to its own XMemMapPhysicalPagesScatter calls. `pool` is the address registered through
// device slot 74 (the 6.5 GB page pool). Each 24-byte entry is {VA, runs, runs*}; a run is
// {kind, pool page, pages} in 64 KiB pages (layout read from the title's code and its data):
// kind 1 maps `pages` pool pages from `pool page` at VA, kind 2 (pool page 0) unmaps `pages` pages
// at VA. A GPU page-mapping update (ASSUMED; no public reference); the VAs seen are GPU-only (not
// the CPU views the title maps itself).
// This layer's GPU sees title memory only through on-demand imports of CPU mappings. The pool is
// the title's CPU view of the same physical pages, so each mapped run is recorded as an alias of
// pool + pool page * 64 KiB (gpu_alias_map, rt/page_alias.hpp) and unmapped runs are dropped: an
// access to the GPU address imports and uses the alias (va_to_buffer / va_to_device /
// va_import_guest). A range whose pool pages are not consecutive is still refused ("not
// importable"). Shader-side raw addresses (the VA table) do not see aliases yet. A range a live
// import already covers stops with a diagnostic (the import would keep the old pages).
struct PageRun {
    uint32_t kind, pool_page, pages;
};
struct PageMapping {
    uint64_t va;
    uint32_t runs, pad;
    const PageRun* run;
};
static_assert(sizeof(PageRun) == 12 && sizeof(PageMapping) == 24);
constinit uint64_t g_gpu_pages_mapped = 0, g_gpu_pages_unmapped = 0;

HRESULT queue_update_page_mappings(Object* self, uint32_t count, const PageMapping* entries,
                                   uint64_t pool, uint32_t a, uint32_t b) {
    void* caller = __builtin_return_address(0);
    static constinit uint64_t calls = 0;
    if (count != 0 && entries == nullptr)
        rt::stub("d3d12_xs.dll", "ID3D12CommandQueue slot 31 (null entries)", caller, count, 0, pool, a);
    uint64_t mapped = 0, unmapped = 0, unaliased = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const PageMapping& e = entries[i];
        if (e.runs == 0 || e.run == nullptr)
            rt::stub("d3d12_xs.dll", "ID3D12CommandQueue slot 31 (entry without runs)", caller, i,
                     e.va, e.runs, 0);
        uint64_t va = e.va;
        for (uint32_t r = 0; r < e.runs; ++r) {
            const PageRun& run = e.run[r];
            if (run.kind != 1 && run.kind != 2)
                rt::stub("d3d12_xs.dll", "ID3D12CommandQueue slot 31 (run kind not examined)",
                         caller, va, run.kind, run.pool_page, run.pages);
            const uint64_t bytes = uint64_t{run.pages} << 16;
            if (allocation_overlaps(va, bytes))
                rt::stub("d3d12_xs.dll",
                         "ID3D12CommandQueue slot 31 (remaps pages a GPU import still holds)",
                         caller, va, bytes, run.kind, run.pool_page);
            if (run.kind == 1) {
                if (!gpu_alias_map(pool, run.pool_page, va, run.pages))
                    ++unaliased;
                mapped += run.pages;
            } else {
                gpu_alias_unmap(va, run.pages);
                unmapped += run.pages;
            }
            va += bytes;
        }
    }
    __atomic_add_fetch(&g_gpu_pages_mapped, mapped, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_gpu_pages_unmapped, unmapped, __ATOMIC_RELAXED);
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 16))
        Line()
            .str("d3d12_xs.dll: ID3D12CommandQueue[31] GPU page mapping update #")
            .dec(n)
            .kv("entries", count)
            .kv("mapped", mapped)
            .kv("unmapped", unmapped)
            .kv("first_va", count != 0 ? entries[0].va : 0)
            .kv("pool", pool)
            .kv("a", a)
            .kv("b", b)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .kv("runs_not_aliased", unaliased)
            .str(" (aliased to the pool's CPU view)")
            .emit();
    if (unaliased != 0) {
        static constinit uint64_t failed = 0;
        if (rt::should_log(rt::bump(&failed), 16))
            Line().str("d3d12_xs.dll: GPU page mapping runs NOT aliased (pool not registered, pages outside it, or "
                       "the alias table full)").kv("runs", unaliased).kv("pool", pool).emit();
    }
    (void)self;
    return kOk;
}

void queue_setup(void** vt) {
    vt[31] = reinterpret_cast<void*>(&queue_update_page_mappings);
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
