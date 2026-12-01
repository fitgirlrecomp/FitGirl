// ID3D12Fence over a Vulkan timeline semaphore. The D3D12 fence value is the semaphore counter.
//
// Slots (public ID3D12Fence; IUnknown 0-2, ID3D12Object 3-6, ID3D12DeviceChild 7):
//    7 GetDevice(riid, void**)          the device, through its QueryInterface
//    8 GetCompletedValue() -> UINT64     vkGetSemaphoreCounterValue
//    9 SetEventOnCompletion(value, h)    h set once the counter reaches value; with h null the
//                                        call blocks until then (D3D12 semantics). A wait that
//                                        cannot finish now runs on a thread of its own.
//   10 Signal(value)                     CPU signal: vkSignalSemaphore (the value must grow,
//                                        a Vulkan rule; a lower value is logged and refused)
// Other slots are diagnostic. Creation flags are kept and logged (flag 1 is SHARED on PC;
// its console meaning is not verified, and sharing is not implemented).
#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "objects.hpp"
#include "recording.hpp"
#include "stats.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void* CreateThread(void*, size_t, rt::DWORD(__stdcall*)(void*), void*,
                                         rt::DWORD, rt::DWORD*);
__declspec(dllimport) rt::BOOL SetEvent(void*);
__declspec(dllimport) rt::BOOL CloseHandle(void*);
}

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

constexpr rt::Guid kFenceIid = rt::guid("0a753dcf-c4d8-4b91-adf6-be5a60d95a76");
constexpr HRESULT kFail = static_cast<HRESULT>(0x80004005);

constinit void* g_vt_fence[kSlots] = {};

struct Fence {
    Object header;
    VkSemaphore semaphore;
    uint32_t flags;
    uint32_t refs;
    // Console slot 12: the title polls the fence through memory (it reads a 64-bit value with
    // monitorx/mwaitx loops), so the value lives in host memory. `mirror` is kept equal to the
    // timeline semaphore's counter by the pump thread below (and by CPU Signal); it never goes
    // backwards. UINT64_MAX would mean "device lost" to the title and is never written.
    alignas(8) volatile uint64_t mirror;
    bool mirrored; // registered with the pump (which then holds a reference)
    void* tracking_lock;
    uint64_t gpu_value, retirement_serial;
};

uint32_t fence_add_ref(Fence* f) {
    return __atomic_add_fetch(&f->refs, 1, __ATOMIC_RELAXED);
}

uint32_t fence_release(Fence* f) {
    const uint32_t left = __atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        const auto& b = vkb::get();
        b.destroy_semaphore(b.device, f->semaphore, nullptr);
        HeapFree(GetProcessHeap(), 0, f);
    }
    return left;
}

// ---- Value mirror (console slot 12) -------------------------------------------------------------
//
// Slot 12 returns the address of the fence's value. The GPU signals the semaphore, nothing writes
// host memory, so a pump thread copies the counters of the fences that were asked for their
// address (about every millisecond: the polling latency this adds is that, the title waits with
// mwaitx). The pump holds a reference to each registered fence and never releases it: fences the
// title asked slot 12 of live for the rest of the process.
constexpr uint32_t kMaxMirrored = 256;
constinit Fence* g_mirrored[kMaxMirrored] = {};
constinit uint32_t g_mirrored_count = 0;
constinit uint32_t g_pump_started = 0;
constinit void* g_mirror_lock = nullptr;
extern "C" __declspec(dllimport) void Sleep(rt::DWORD);
extern "C" __declspec(dllimport) void AcquireSRWLockExclusive(void*);
extern "C" __declspec(dllimport) void ReleaseSRWLockExclusive(void*);

void mirror_update(Fence* f) {
    const auto& b = vkb::get();
    uint64_t v = 0;
    if (b.get_semaphore_counter(b.device, f->semaphore, &v) != VK_SUCCESS || v == ~uint64_t{0})
        return;
    if (v > f->mirror)
        f->mirror = v;
}

rt::DWORD __stdcall mirror_pump(void*) {
    for (;;) {
        AcquireSRWLockExclusive(&g_mirror_lock);
        const uint32_t n = g_mirrored_count;
        for (uint32_t i = 0; i < n; ++i)
            mirror_update(g_mirrored[i]);
        ReleaseSRWLockExclusive(&g_mirror_lock);
        Sleep(1);
    }
}

// Slot 12: the address of the fence's 64-bit value.
volatile uint64_t* fence_value_address(Fence* f) {
    static constinit uint64_t calls = 0;
    log_call(&f->header, 12, "value address (polled by the title)", &calls,
             __builtin_return_address(0));
    AcquireSRWLockExclusive(&g_mirror_lock);
    if (!f->mirrored) {
        if (g_mirrored_count == kMaxMirrored) {
            ReleaseSRWLockExclusive(&g_mirror_lock);
            rt::stub("d3d12_xs.dll", "ID3D12Fence::slot 12 (more than 256 polled fences)",
                     __builtin_return_address(0), 0, 0, 0, 0);
        }
        f->mirrored = true;
        __atomic_add_fetch(&f->refs, 1, __ATOMIC_RELAXED);
        g_mirrored[g_mirrored_count++] = f;
    }
    mirror_update(f);
    ReleaseSRWLockExclusive(&g_mirror_lock);
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&g_pump_started, &expected, 1, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE)) {
        void* t = CreateThread(nullptr, 0, &mirror_pump, nullptr, 0, nullptr);
        if (t == nullptr)
            rt::stub("d3d12_xs.dll", "ID3D12Fence::slot 12 (pump thread)",
                     __builtin_return_address(0), 0, 0, 0, 0);
        CloseHandle(t);
    }
    return &f->mirror;
}

HRESULT get_device(Fence*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

uint64_t completed_value(Fence* f) {
    const auto& b = vkb::get();
    uint64_t v = 0;
    const VkResult r = b.get_semaphore_counter(b.device, f->semaphore, &v);
    if (r != VK_SUCCESS) {
        Line()
            .str("d3d12_xs.dll: fence GetCompletedValue")
            .kv("VkResult", static_cast<uint32_t>(r))
            .emit();
        return ~uint64_t{0}; // D3D12 reports UINT64_MAX after device removal
    }
    return v;
}

uint64_t retirement_ticket(Fence* f, uint64_t value) {
    AcquireSRWLockExclusive(&f->tracking_lock);
    const uint64_t ticket = f->gpu_value == value ? f->retirement_serial : 0;
    ReleaseSRWLockExclusive(&f->tracking_lock);
    return ticket;
}

bool wait_value(Fence* f, uint64_t value) {
    const auto& b = vkb::get();
    VkSemaphoreWaitInfo wi{};
    wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wi.semaphoreCount = 1;
    wi.pSemaphores = &f->semaphore;
    wi.pValues = &value;
    const bool complete = b.wait_semaphores(b.device, &wi, ~uint64_t{0}) == VK_SUCCESS;
    if (complete)
        wait_for_retirement(retirement_ticket(f, value));
    return complete;
}

struct Waiter {
    Fence* fence;
    uint64_t value;
    void* event;
};

rt::DWORD __stdcall waiter_thread(void* p) {
    auto* w = static_cast<Waiter*>(p);
    if (!wait_value(w->fence, w->value))
        Line().str("d3d12_xs.dll: fence waiter failed").kv("value", w->value).emit();
    // Drop the waiter's reference first: whoever wakes on the event then holds the last one.
    void* event = w->event;
    fence_release(w->fence);
    HeapFree(GetProcessHeap(), 0, w);
    SetEvent(event);
    return 0;
}

HRESULT set_event_on_completion(Fence* f, uint64_t value, void* event) {
    static constinit uint64_t calls = 0;
    log_call(&f->header, 9, "SetEventOnCompletion", &calls, __builtin_return_address(0), value,
             reinterpret_cast<uint64_t>(event));
    if (completed_value(f) >= value) {
        wait_for_retirement(retirement_ticket(f, value));
        if (event != nullptr)
            SetEvent(event);
        return kOk;
    }
    if (event == nullptr) {
        stats::add(stats::kFenceWaitsBlocking);
        return wait_value(f, value) ? kOk : kFail;
    }
    stats::add(stats::kFenceWaitThreads);
    auto* w = static_cast<Waiter*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Waiter)));
    if (w == nullptr)
        return kOutOfMemory;
    fence_add_ref(f); // the waiter keeps the fence alive
    *w = Waiter{f, value, event};
    void* t = CreateThread(nullptr, 0, &waiter_thread, w, 0, nullptr);
    if (t == nullptr) {
        fence_release(f);
        HeapFree(GetProcessHeap(), 0, w);
        return kFail;
    }
    CloseHandle(t);
    return kOk;
}

HRESULT signal(Fence* f, uint64_t value) {
    // A CPU signal does not certify completion of a GPU submission with the same value.
    AcquireSRWLockExclusive(&f->tracking_lock);
    f->retirement_serial = 0;
    ReleaseSRWLockExclusive(&f->tracking_lock);
    static constinit uint64_t calls = 0;
    stats::add(stats::kFenceSignalsCpu);
    log_call(&f->header, 10, "Signal", &calls, __builtin_return_address(0), value);
    const auto& b = vkb::get();
    if (value <= completed_value(f)) {
        if (value == completed_value(f))
            return kOk;
        Line().str("d3d12_xs.dll: fence Signal to a lower value refused").kv("value", value).emit();
        return kInvalidArg;
    }
    VkSemaphoreSignalInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
    si.semaphore = f->semaphore;
    si.value = value;
    const VkResult r = b.signal_semaphore(b.device, &si);
    if (r == VK_SUCCESS && f->mirrored)
        mirror_update(f);
    return r == VK_SUCCESS ? kOk : kFail;
}

} // namespace

VkSemaphore fence_semaphore(void* fence) {
    auto* f = static_cast<Fence*>(fence);
    if (f == nullptr || f->header.magic != rt::com::kObjectMagic || f->header.vtable != g_vt_fence)
        return VK_NULL_HANDLE;
    return f->semaphore;
}

// The fence's value is already guaranteed to reach `value`: a submitted GPU Signal or the current
// counter (CPU Signal included) is at least that high. A GPU Wait for anything else waits for a
// signal that has not been submitted yet.
bool fence_value_promised(void* object, uint64_t value, uint64_t* gpu, uint64_t* now) {
    auto* f = static_cast<Fence*>(object);
    AcquireSRWLockExclusive(&f->tracking_lock);
    *gpu = f->gpu_value;
    ReleaseSRWLockExclusive(&f->tracking_lock);
    *now = __atomic_load_n(&f->mirror, __ATOMIC_ACQUIRE);
    return value <= *gpu || value <= *now;
}

void fence_track_submission(void* object, uint64_t value, uint64_t serial) {
    auto* f = static_cast<Fence*>(object);
    AcquireSRWLockExclusive(&f->tracking_lock);
    if (serial > f->retirement_serial) {
        f->gpu_value = value;
        f->retirement_serial = serial;
    }
    ReleaseSRWLockExclusive(&f->tracking_lock);
}

void fence_setup() {
    init_vtable(g_vt_fence, "ID3D12Fence");
    g_vt_fence[6] = reinterpret_cast<void*>(&object_set_name);
    g_vt_fence[1] = reinterpret_cast<void*>(&fence_add_ref);
    g_vt_fence[2] = reinterpret_cast<void*>(&fence_release);
    g_vt_fence[7] = reinterpret_cast<void*>(&get_device);
    g_vt_fence[8] = reinterpret_cast<void*>(&completed_value);
    g_vt_fence[9] = reinterpret_cast<void*>(&set_event_on_completion);
    g_vt_fence[10] = reinterpret_cast<void*>(&signal);
    g_vt_fence[12] = reinterpret_cast<void*>(&fence_value_address);
}

HRESULT create_fence(uint64_t initial_value, uint32_t flags, const void* riid, void** out) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kFenceIid)) {
        Line().str("d3d12_xs.dll: CreateFence riid=").guid(riid).str(" unknown, stopping").emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateFence(unknown riid)",
                 __builtin_return_address(0), initial_value, flags,
                 reinterpret_cast<uint64_t>(riid), reinterpret_cast<uint64_t>(out));
    }
    const auto& b = vkb::get();
    VkSemaphoreTypeCreateInfo type{};
    type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = initial_value;
    VkSemaphoreCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    ci.pNext = &type;
    VkSemaphore sem = VK_NULL_HANDLE;
    const VkResult r = b.create_semaphore(b.device, &ci, nullptr, &sem);
    if (r != VK_SUCCESS) {
        Line()
            .str("d3d12_xs.dll: CreateFence vkCreateSemaphore")
            .kv("VkResult", static_cast<uint32_t>(r))
            .emit();
        return kOutOfMemory;
    }
    auto* f = static_cast<Fence*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Fence)));
    if (f == nullptr) {
        b.destroy_semaphore(b.device, sem, nullptr);
        return kOutOfMemory;
    }
    *f = Fence{{g_vt_fence, "d3d12_xs.dll", "ID3D12Fence", &kFenceIid}, sem, flags, 1, initial_value, false, nullptr, 0, 0};
    static constinit uint64_t created = 0;
    if (rt::should_log(rt::bump(&created), 32))
        Line()
            .str("d3d12_xs.dll: fence created")
            .kv("fence", reinterpret_cast<uint64_t>(f))
            .kv("initial", initial_value)
            .kv("flags", flags)
            .emit();
    *out = f;
    return kOk;
}

} // namespace d3d
