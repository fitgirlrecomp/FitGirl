#include "recording.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
__declspec(dllimport) rt::BOOL SleepConditionVariableSRW(void*, void*, rt::DWORD, rt::DWORD);
__declspec(dllimport) void WakeAllConditionVariable(void*);
__declspec(dllimport) void* CreateThread(void*, size_t, rt::DWORD (*)(void*), void*, rt::DWORD,
                                         void*);
__declspec(dllimport) rt::BOOL CloseHandle(void*);
__declspec(dllimport) rt::BOOL GetModuleHandleExW(rt::DWORD, const wchar_t*, void**);
}

namespace d3d {
namespace {
void ref(const void* object, unsigned slot) {
    using Fn = uint32_t (*)(const void*);
    auto vt = *static_cast<void* const* const*>(object);
    reinterpret_cast<Fn>(vt[slot])(object);
}
} // namespace

struct RetainedObject {
    RetainedObject* next;
    const void* object;
};

Recording* recording_create(CommandAllocator* allocator) {
    auto* r = static_cast<Recording*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Recording)));
    if (!r)
        return nullptr;
    ref(allocator, 1);
    *r = {1, allocator, allocator->generation, 0, true, false, nullptr, nullptr, 0, nullptr};
    return r;
}
void recording_retain(Recording* r) {
    __atomic_add_fetch(&r->refs, 1, __ATOMIC_RELAXED);
}
void recording_release(Recording* r) {
    if (!r || __atomic_sub_fetch(&r->refs, 1, __ATOMIC_ACQ_REL))
        return;
    while (r->objects) {
        auto* entry = r->objects;
        r->objects = entry->next;
        ref(entry->object, 2);
        HeapFree(GetProcessHeap(), 0, entry);
    }
    late_bindings_free(r->late);
    ref(r->allocator, 2);
    HeapFree(GetProcessHeap(), 0, r);
}
bool recording_hold(Recording* r, const void* object) {
    if (!object)
        return true;
    for (auto* entry = r->objects; entry; entry = entry->next)
        if (entry->object == object)
            return true;
    auto* entry =
        static_cast<RetainedObject*>(HeapAlloc(GetProcessHeap(), 0, sizeof(RetainedObject)));
    if (!entry) {
        r->valid = false; // Close/Execute must refuse this recording.
        return false;
    }
    ref(object, 1);
    *entry = {r->objects, object};
    r->objects = entry;
    return true;
}

namespace {
struct Submission {
    Submission* next;
    uint64_t serial;
    uint32_t count;
    void* fence;
    Recording** recordings;
};
constinit void* lock = nullptr;
constinit void* changed = nullptr;
constinit VkSemaphore timeline = VK_NULL_HANDLE;
constinit uint64_t next_serial = 0;
constinit uint64_t retired_serial = 0;
constinit Submission* head = nullptr;
constinit Submission* tail = nullptr;

void release_submission(Submission* s) {
    for (uint32_t i = 0; i < s->count; ++i) {
        auto* r = s->recordings[i];
        __atomic_store_n(&r->pending, 0, __ATOMIC_RELEASE);
        recording_release(r);
    }
    if (s->fence)
        ref(s->fence, 2);
    HeapFree(GetProcessHeap(), 0, s);
}

rt::DWORD retire(void*) {
    const auto& b = vkb::get();
    for (;;) {
        AcquireSRWLockExclusive(&lock);
        while (!head)
            SleepConditionVariableSRW(&changed, &lock, 0xffffffff, 0);
        Submission* s = head;
        ReleaseSRWLockExclusive(&lock);
        VkSemaphoreWaitInfo wi{};
        wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        wi.semaphoreCount = 1;
        wi.pSemaphores = &timeline;
        wi.pValues = &s->serial;
        VkResult result = b.wait_semaphores(b.device, &wi, UINT64_MAX);
        if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
            rt::Line().str("d3d12_xs.dll: retirement wait failed").kv("VkResult", result).emit();
            ExitProcess(86);
        }
        AcquireSRWLockExclusive(&lock);
        head = s->next;
        if (!head)
            tail = nullptr;
        ReleaseSRWLockExclusive(&lock);
        const uint64_t serial = s->serial;
        release_submission(s);
        AcquireSRWLockExclusive(&lock);
        retired_serial = serial;
        WakeAllConditionVariable(&changed);
        ReleaseSRWLockExclusive(&lock);
    }
}

// Called under lock, once. The backend is process-wide. Pin this module while its retirement
// worker owns code and Vulkan handles, even if a caller releases its LoadLibrary handle.
bool initialize() {
    if (timeline)
        return true;
    const auto& b = vkb::get();
    VkSemaphoreTypeCreateInfo type{};
    type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    ci.pNext = &type;
    if (b.create_semaphore(b.device, &ci, nullptr, &timeline) != VK_SUCCESS)
        return false;
    void* module = nullptr;
    void* thread = nullptr;
    if (GetModuleHandleExW(5 /* PIN | FROM_ADDRESS */, reinterpret_cast<const wchar_t*>(&retire),
                           &module))
        thread = CreateThread(nullptr, 0, retire, nullptr, 0, nullptr);
    if (!thread) {
        b.destroy_semaphore(b.device, timeline, nullptr);
        timeline = VK_NULL_HANDLE;
        return false;
    }
    CloseHandle(thread);
    return true;
}
} // namespace

VkResult submit_recordings(const VkSubmitInfo2& info, Recording* const* recordings, uint32_t count,
                           void* fence, uint64_t* serial) {
    // Existing queue paths signal at most one application semaphore.
    if (info.signalSemaphoreInfoCount > 1)
        return VK_ERROR_INITIALIZATION_FAILED;
    auto* s = static_cast<Submission*>(
        HeapAlloc(GetProcessHeap(), 0, sizeof(Submission) + count * sizeof(Recording*)));
    if (!s)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    *s = {nullptr, 0, 0, fence, reinterpret_cast<Recording**>(s + 1)};
    AcquireSRWLockExclusive(&lock);
    if (!initialize()) {
        ReleaseSRWLockExclusive(&lock);
        HeapFree(GetProcessHeap(), 0, s);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    for (uint32_t i = 0; i < count; ++i) {
        auto* r = recordings[i];
        uint32_t idle = 0;
        if (!r->valid || r->generation != r->allocator->generation ||
            !__atomic_compare_exchange_n(&r->pending, &idle, 1, false, __ATOMIC_ACQ_REL,
                                         __ATOMIC_RELAXED)) {
            ReleaseSRWLockExclusive(&lock);
            // fence has not been retained yet.
            s->fence = nullptr;
            release_submission(s);
            return VK_ERROR_VALIDATION_FAILED_EXT;
        }
        recording_retain(r);
        s->recordings[s->count++] = r;
        if (r->indirect_addresses && !retain_gpu_allocations(r)) {
            ReleaseSRWLockExclusive(&lock);
            s->fence = nullptr;
            release_submission(s);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    if (fence)
        ref(fence, 1);
    s->serial = ++next_serial;
    VkSemaphoreSubmitInfo signals[2]{};
    if (info.signalSemaphoreInfoCount)
        signals[0] = info.pSignalSemaphoreInfos[0];
    auto& signal = signals[info.signalSemaphoreInfoCount];
    signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signal.semaphore = timeline;
    signal.value = s->serial;
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submitted = info;
    submitted.signalSemaphoreInfoCount++;
    submitted.pSignalSemaphoreInfos = signals;
    VkResult result = vkb::submit(&submitted, 1);
    if (result == VK_SUCCESS) {
        if (serial)
            *serial = s->serial;
        for (uint32_t i = 0; i < count; ++i)
            recordings[i]->allocator->last_submission = s->serial;
        if (tail)
            tail->next = s;
        else
            head = s;
        tail = s;
        WakeAllConditionVariable(&changed);
    }
    ReleaseSRWLockExclusive(&lock);
    if (result != VK_SUCCESS)
        release_submission(s);
    return result;
}
bool allocator_busy(CommandAllocator* allocator) {
    AcquireSRWLockExclusive(&lock);
    uint64_t completed = 0;
    const bool busy =
        allocator->last_submission &&
        (!timeline ||
         vkb::get().get_semaphore_counter(vkb::get().device, timeline, &completed) != VK_SUCCESS ||
         completed < allocator->last_submission);
    ReleaseSRWLockExclusive(&lock);
    return busy;
}
void wait_for_retirement(uint64_t serial) {
    if (!serial)
        return;
    AcquireSRWLockExclusive(&lock);
    while (retired_serial < serial)
        SleepConditionVariableSRW(&changed, &lock, 0xffffffff, 0);
    ReleaseSRWLockExclusive(&lock);
}
} // namespace d3d
