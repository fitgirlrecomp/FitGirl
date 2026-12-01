// Task queues (XTaskQueue.h) and XAsync (XAsync.h, XAsyncProvider.h): the runtime's task-queue
// provider. Our own implementation (MIT) of the public GDK contracts; the reference projects
// studied (VIctory, GPL-3) were not copied.
//
// Slots. The order comes from the reference study; the slots marked [title] were confirmed at
// the title's call sites (arguments and use of the result), the others follow the public
// signature until the title calls them:
//    3 XAsyncGetStatus(block, wait)                 4 XAsyncGetResultSize(block, size_t*)
//    5 XAsyncCancel(block)                          6 XAsyncRun(block, work)
//    7 XAsyncBegin(block, context, identity, name, provider)
//    9 XAsyncSchedule(block, delayMs)              10 XAsyncComplete(block, hr, requiredSize)
//   11 XAsyncGetResult(block, identity, size, buffer, used*)
//   12 XTaskQueueCreate [title]                   13 XTaskQueueCreateComposite [title]
//   14 XTaskQueueGetPort [title]                  15 XTaskQueueDuplicateHandle [title]
//   16 XTaskQueueDispatch(queue, port, timeoutMs) 17 XTaskQueueCloseHandle [title]
//   18 XTaskQueueSubmitCallback(queue, port, context, callback)
//   19 XTaskQueueSubmitDelayedCallback(queue, port, delayMs, context, callback)
//   25 XTaskQueueGetCurrentProcessTaskQueue [title]
//   29 the runtime's thread check [title] (a no-op here)
// Not implemented (diagnostic stops): delays other than 0, Terminate, monitors, wait handles,
// SetCurrentProcessTaskQueue.
//
// Dispatch, per port (a queue's Work and Completion ports have their own mode):
//   Immediate: the callback runs inside the submit call.
//   ThreadPool: a pool of worker threads of this DLL runs the callbacks, in no particular order.
//   SerializedThreadPool: the same workers, one callback of the port at a time, in order.
//   Manual: the callbacks wait in the port until XTaskQueueDispatch runs one.
// A composite queue owns no dispatch: what is submitted to it goes to its target ports.
// Every pending callback holds a reference on the queue that dispatches it.
//
// XAsync: the block's internal words hold our state, the status, the required result size and
// flags, so the status stays readable after the call is cleaned up. Begin calls the provider's
// Begin; Schedule queues DoWork on the Work port; a DoWork that returns anything but E_PENDING
// completes the call with that result. Complete stores the status and size, cleans the call up
// (provider Cleanup) when it failed or has no result, wakes XAsyncGetStatus(wait) callers and
// queues the block's completion callback on the Completion port. GetResult hands the result
// buffer to the provider's GetResult, then cleans up.
#include "xasync.hpp"

#include <rt/com.hpp>
#include <rt/diag.hpp>

extern "C" {
__declspec(dllimport) void AcquireSRWLockExclusive(void**);
__declspec(dllimport) void ReleaseSRWLockExclusive(void**);
__declspec(dllimport) rt::BOOL SleepConditionVariableSRW(void**, void**, rt::DWORD, uint32_t);
__declspec(dllimport) void WakeAllConditionVariable(void**);
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void* CreateThread(void*, size_t, rt::DWORD (*)(void*), void*, rt::DWORD,
                                         rt::DWORD*);
__declspec(dllimport) rt::BOOL CloseHandle(void*);
}

namespace xgr {
namespace {

using namespace rt::com;
using rt::Line;

void* alloc(size_t n) {
    return HeapAlloc(GetProcessHeap(), 0x8 /* HEAP_ZERO_MEMORY */, n);
}
void release_memory(void* p) {
    HeapFree(GetProcessHeap(), 0, p);
}

// ---- Queues ---------------------------------------------------------------------------------

// XTaskQueueDispatchMode: Manual, ThreadPool, SerializedThreadPool, Immediate.
enum : uint32_t { kManual = 0, kThreadPool = 1, kSerialized = 2, kImmediate = 3, kModes = 4 };
constexpr uint32_t kQueueMagic = 0x51554555; // "UEUQ"
constexpr uint32_t kPortMagic = 0x54524f50;  // "PORT"

using Callback = void (*)(void* context, bool canceled);
struct Queue;
struct Item {
    Item* next;
    struct Port* port;
    Callback callback;
    void* context;
};
struct Port {
    uint32_t magic;
    uint32_t index; // XTaskQueuePort: Work 0, Completion 1
    Queue* queue;
    Item *head, *tail; // Manual: waiting callbacks; Serialized: those behind the running one
    bool running;      // Serialized: a callback of this port is queued or running
};
struct Queue {
    uint32_t magic;
    uint32_t work_mode;
    uint32_t completion_mode;
    uint32_t refs;
    Port port[2];
    Port* target[2]; // where work and completions go: its own ports, or a composite's ports
};

constinit void* g_lock = nullptr; // every queue's lists, the pool's list and the async states
constinit void* g_cv = nullptr;   // anything listed or completed
constinit Item *g_jobs_head = nullptr, *g_jobs_tail = nullptr;
constinit uint32_t g_workers = 0;
constexpr uint32_t kWorkers = 4;

extern Queue g_process_queue;
constinit Queue g_process_queue{kQueueMagic, kThreadPool, kThreadPool, 1,
                                {{kPortMagic, 0, &g_process_queue, nullptr, nullptr, false},
                                 {kPortMagic, 1, &g_process_queue, nullptr, nullptr, false}},
                                {&g_process_queue.port[0], &g_process_queue.port[1]}};

uint32_t mode_of(const Port* p) {
    return p->index == 0 ? p->queue->work_mode : p->queue->completion_mode;
}
bool is_queue(const Queue* q) {
    return q != nullptr && q->magic == kQueueMagic;
}

void push(Item*& head, Item*& tail, Item* it) {
    it->next = nullptr;
    (tail != nullptr ? tail->next : head) = it;
    tail = it;
}
Item* pop(Item*& head, Item*& tail) {
    Item* it = head;
    if (it != nullptr) {
        head = it->next;
        if (head == nullptr)
            tail = nullptr;
    }
    return it;
}

// XTaskQueueCloseHandle: the last reference frees the queue (a composite then drops its
// references on its ports' queues). The process queue is never freed.
void queue_release_ref(Queue* q) {
    if (q == nullptr || q == &g_process_queue)
        return;
    if (__atomic_sub_fetch(&q->refs, 1, __ATOMIC_ACQ_REL) != 0)
        return;
    Queue* targets[2] = {q->target[0]->queue, q->target[1]->queue};
    q->magic = 0;
    release_memory(q);
    for (Queue* t : targets)
        if (t != q)
            queue_release_ref(t);
}
void queue_add_ref(Queue* q) {
    __atomic_add_fetch(&q->refs, 1, __ATOMIC_RELAXED);
}

// Runs one item outside the lock, then lets its serialized port go on, then frees it.
void run_item(Item* it) {
    it->callback(it->context, false);
    Port* p = it->port;
    if (mode_of(p) == kSerialized) {
        AcquireSRWLockExclusive(&g_lock);
        if (Item* next = pop(p->head, p->tail))
            push(g_jobs_head, g_jobs_tail, next);
        else
            p->running = false;
        WakeAllConditionVariable(&g_cv);
        ReleaseSRWLockExclusive(&g_lock);
    }
    queue_release_ref(p->queue);
    release_memory(it);
}

rt::DWORD worker(void*) {
    for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        while (g_jobs_head == nullptr)
            SleepConditionVariableSRW(&g_cv, &g_lock, 0xffffffff, 0);
        Item* it = pop(g_jobs_head, g_jobs_tail);
        ReleaseSRWLockExclusive(&g_lock);
        run_item(it);
    }
}

// Caller holds g_lock.
bool ensure_workers_locked() {
    while (g_workers < kWorkers) {
        void* t = CreateThread(nullptr, 0, &worker, nullptr, 0, nullptr);
        if (t == nullptr)
            return g_workers != 0;
        CloseHandle(t);
        ++g_workers;
    }
    return true;
}

HRESULT submit(Queue* q, uint32_t port_index, void* context, Callback callback) {
    if (!is_queue(q) || port_index > 1 || callback == nullptr)
        return kInvalidArg;
    Port* p = q->target[port_index];
    auto* it = static_cast<Item*>(alloc(sizeof(Item)));
    if (it == nullptr)
        return kOutOfMemory;
    *it = Item{nullptr, p, callback, context};
    queue_add_ref(p->queue);
    const uint32_t mode = mode_of(p);
    if (mode == kImmediate) {
        run_item(it);
        return kOk;
    }
    AcquireSRWLockExclusive(&g_lock);
    HRESULT hr = kOk;
    if (mode == kManual) {
        push(p->head, p->tail, it);
    } else if (!ensure_workers_locked()) {
        hr = kOutOfMemory;
    } else if (mode == kSerialized && p->running) {
        push(p->head, p->tail, it);
    } else {
        p->running = mode == kSerialized;
        push(g_jobs_head, g_jobs_tail, it);
    }
    WakeAllConditionVariable(&g_cv);
    ReleaseSRWLockExclusive(&g_lock);
    if (hr != kOk) {
        queue_release_ref(p->queue);
        release_memory(it);
    }
    return hr;
}

// ---- Queue methods --------------------------------------------------------------------------

HRESULT queue_create(const Object* self, uint32_t work_mode, uint32_t completion_mode,
                     Queue** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 12, "XTaskQueueCreate", &calls, __builtin_return_address(0), work_mode,
             completion_mode, reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (work_mode >= kModes || completion_mode >= kModes)
        return kInvalidArg;
    auto* q = static_cast<Queue*>(alloc(sizeof(Queue)));
    if (q == nullptr)
        return kOutOfMemory;
    *q = Queue{kQueueMagic, work_mode, completion_mode, 1,
               {{kPortMagic, 0, q, nullptr, nullptr, false}, {kPortMagic, 1, q, nullptr, nullptr, false}},
               {&q->port[0], &q->port[1]}};
    *out = q;
    Line()
        .str("xgameruntime: task-queue created")
        .kv("handle", reinterpret_cast<uint64_t>(q))
        .kv("work", work_mode)
        .kv("completion", completion_mode)
        .emit();
    return kOk;
}

// The title passes one queue's Work port for both ports (boot s12).
HRESULT queue_create_composite(const Object* self, Port* work, Port* completion, Queue** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 13, "XTaskQueueCreateComposite", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(work), reinterpret_cast<uint64_t>(completion),
             reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (work == nullptr || completion == nullptr || work->magic != kPortMagic ||
        completion->magic != kPortMagic)
        return kInvalidArg;
    auto* q = static_cast<Queue*>(alloc(sizeof(Queue)));
    if (q == nullptr)
        return kOutOfMemory;
    *q = Queue{kQueueMagic, work->queue->work_mode, completion->queue->completion_mode, 1,
               {{kPortMagic, 0, q, nullptr, nullptr, false}, {kPortMagic, 1, q, nullptr, nullptr, false}},
               {work, completion}};
    queue_add_ref(work->queue);
    queue_add_ref(completion->queue);
    *out = q;
    Line()
        .str("xgameruntime: composite task-queue created")
        .kv("handle", reinterpret_cast<uint64_t>(q))
        .kv("work_port_of", reinterpret_cast<uint64_t>(work->queue))
        .kv("completion_port_of", reinterpret_cast<uint64_t>(completion->queue))
        .emit();
    return kOk;
}

void queue_close(const Object* self, Queue* queue) {
    static constinit uint64_t calls = 0;
    log_call(self, 17, "XTaskQueueCloseHandle", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(queue));
    if (!is_queue(queue))
        rt::stub("xgameruntime.dll", "XTaskQueueCloseHandle (not a queue)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(queue), 0, 0, 0);
    queue_release_ref(queue);
}

HRESULT queue_get_port(const Object* self, Queue* queue, uint32_t port, Port** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 14, "XTaskQueueGetPort", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(queue), port, reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (!is_queue(queue) || port > 1)
        return kInvalidArg;
    // A composite's port is the port it routes to (so a composite of a composite reaches the
    // dispatching queue, and Manual ports are dispatched where the work actually waits).
    *out = queue->target[port];
    return kOk;
}

HRESULT queue_duplicate(const Object* self, Queue* queue, Queue** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 15, "XTaskQueueDuplicateHandle", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(queue), reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (!is_queue(queue))
        return kInvalidArg;
    queue_add_ref(queue);
    *out = queue;
    return kOk;
}

// When it answers false and no queue was passed, the title's async code fails with
// E_NO_TASK_QUEUE (boot s12).
bool process_queue(const Object* self, Queue** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 25, "XTaskQueueGetCurrentProcessTaskQueue", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return false;
    queue_add_ref(&g_process_queue);
    *out = &g_process_queue;
    return true;
}

void check_thread(const Object* self) {
    static constinit uint64_t calls = 0;
    log_call(self, 29, "check-thread (no-op)", &calls, __builtin_return_address(0));
}

HRESULT queue_submit(const Object* self, Queue* queue, uint32_t port, void* context,
                     Callback callback) {
    static constinit uint64_t calls = 0;
    log_call(self, 18, "XTaskQueueSubmitCallback", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(queue), port, reinterpret_cast<uint64_t>(callback));
    return submit(queue, port, context, callback);
}

HRESULT queue_submit_delayed(const Object* self, Queue* queue, uint32_t port, uint32_t delay,
                             void* context, Callback callback) {
    static constinit uint64_t calls = 0;
    log_call(self, 19, "XTaskQueueSubmitDelayedCallback", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(queue), port, delay);
    if (delay != 0)
        rt::stub("xgameruntime.dll", "XTaskQueueSubmitDelayedCallback (delay not implemented)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(queue), port, delay, 0);
    return submit(queue, port, context, callback);
}

// Manual ports only: runs one waiting callback, waiting up to `timeout` ms for one.
bool queue_dispatch(const Object* self, Queue* queue, uint32_t port, uint32_t timeout) {
    static constinit uint64_t calls = 0;
    log_call(self, 16, "XTaskQueueDispatch", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(queue), port, timeout);
    if (!is_queue(queue) || port > 1)
        return false;
    Port* p = queue->target[port];
    if (mode_of(p) != kManual)
        return false;
    AcquireSRWLockExclusive(&g_lock);
    if (p->head == nullptr && timeout != 0)
        SleepConditionVariableSRW(&g_cv, &g_lock, timeout, 0);
    Item* it = pop(p->head, p->tail);
    ReleaseSRWLockExclusive(&g_lock);
    if (it == nullptr)
        return false;
    run_item(it);
    return true;
}

// ---- XAsync ---------------------------------------------------------------------------------

constexpr uint32_t kAsyncMagic = 0x43595341; // "ASYC"
enum : uintptr_t { kFlagBegun = 1 };
struct AsyncState {
    uint32_t magic;
    uint32_t refs; // the call itself, and each queued DoWork / completion callback
    AsyncBlock* block;
    AsyncProvider provider;
    void* context;
    const void* identity;
    Queue* queue;
    bool completed, cleaned;
};

HRESULT status_of(const AsyncBlock* b) {
    return static_cast<HRESULT>(__atomic_load_n(&b->internal[1], __ATOMIC_ACQUIRE));
}
AsyncState* state_of(const AsyncBlock* b) {
    auto* s = reinterpret_cast<AsyncState*>(__atomic_load_n(&b->internal[0], __ATOMIC_ACQUIRE));
    return s != nullptr && s->magic == kAsyncMagic ? s : nullptr;
}

void state_release(AsyncState* s) {
    if (__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL) != 0)
        return;
    __atomic_store_n(&s->block->internal[0], uintptr_t{0}, __ATOMIC_RELEASE);
    queue_release_ref(s->queue);
    s->magic = 0;
    release_memory(s);
}

HRESULT call_provider(AsyncState* s, uint32_t op, size_t size = 0, void* buffer = nullptr) {
    const AsyncProviderData d{s->block, size, buffer, s->context};
    return s->provider(op, &d);
}

// Cleans up once; drops the call's own reference.
void cleanup(AsyncState* s) {
    AcquireSRWLockExclusive(&g_lock);
    const bool first = !s->cleaned;
    s->cleaned = true;
    ReleaseSRWLockExclusive(&g_lock);
    if (!first)
        return;
    call_provider(s, kOpCleanup);
    state_release(s);
}

void completion_callback(void* context, bool) {
    auto* s = static_cast<AsyncState*>(context);
    s->block->callback(s->block);
    state_release(s);
}

void do_work(void* context, bool) {
    auto* s = static_cast<AsyncState*>(context);
    AcquireSRWLockExclusive(&g_lock);
    const bool done = s->completed;
    ReleaseSRWLockExclusive(&g_lock);
    if (!done) {
        const HRESULT hr = call_provider(s, kOpDoWork);
        if (hr != kPending)
            async_complete(s->block, hr, 0);
    }
    state_release(s);
}

HRESULT run_provider(uint32_t op, const AsyncProviderData* d) {
    using Work = HRESULT (*)(AsyncBlock*);
    if (op == kOpBegin)
        return async_schedule(d->async, 0);
    if (op == kOpDoWork)
        return reinterpret_cast<Work>(d->context)(d->async);
    return kOk;
}

// ---- XAsync methods (the title's view: `this` first) -----------------------------------------

HRESULT m_get_status(const Object* self, AsyncBlock* b, bool wait) {
    static constinit uint64_t calls = 0;
    log_call(self, 3, "XAsyncGetStatus", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(b), wait);
    if (b == nullptr || (b->internal[3] & kFlagBegun) == 0)
        return kInvalidArg;
    if (wait) {
        AcquireSRWLockExclusive(&g_lock);
        while (status_of(b) == kPending)
            SleepConditionVariableSRW(&g_cv, &g_lock, 0xffffffff, 0);
        ReleaseSRWLockExclusive(&g_lock);
    }
    return status_of(b);
}

HRESULT m_get_result_size(const Object* self, AsyncBlock* b, size_t* size) {
    static constinit uint64_t calls = 0;
    log_call(self, 4, "XAsyncGetResultSize", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(b));
    if (b == nullptr || size == nullptr || (b->internal[3] & kFlagBegun) == 0)
        return kInvalidArg;
    const HRESULT hr = status_of(b);
    if (hr < 0)
        return hr;
    *size = b->internal[2];
    return kOk;
}

void m_cancel(const Object* self, AsyncBlock* b) {
    static constinit uint64_t calls = 0;
    log_call(self, 5, "XAsyncCancel", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(b));
    AsyncState* s = b != nullptr ? state_of(b) : nullptr;
    if (s == nullptr || status_of(b) != kPending)
        return;
    call_provider(s, kOpCancel);
    async_complete(b, kAbort, 0); // ignored when the provider completed it
}

HRESULT m_run(const Object* self, AsyncBlock* b, HRESULT (*work)(AsyncBlock*)) {
    static constinit uint64_t calls = 0;
    log_call(self, 6, "XAsyncRun", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(b), reinterpret_cast<uint64_t>(work));
    if (work == nullptr)
        return kInvalidArg;
    return async_begin(b, reinterpret_cast<void*>(work), reinterpret_cast<const void*>(&run_provider),
                       "XAsyncRun", &run_provider);
}

HRESULT m_begin(const Object* self, AsyncBlock* b, void* context, const void* identity,
                const char* name, AsyncProvider provider) {
    static constinit uint64_t calls = 0;
    log_call(self, 7, "XAsyncBegin", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(b), reinterpret_cast<uint64_t>(identity),
             reinterpret_cast<uint64_t>(provider));
    return async_begin(b, context, identity, name, provider);
}

HRESULT m_schedule(const Object* self, AsyncBlock* b, uint32_t delay) {
    static constinit uint64_t calls = 0;
    log_call(self, 9, "XAsyncSchedule", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(b), delay);
    return async_schedule(b, delay);
}

void m_complete(const Object* self, AsyncBlock* b, HRESULT hr, size_t required) {
    static constinit uint64_t calls = 0;
    log_call(self, 10, "XAsyncComplete", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(b), static_cast<uint32_t>(hr), required);
    async_complete(b, hr, required);
}

HRESULT m_get_result(const Object* self, AsyncBlock* b, const void* identity, size_t size,
                     void* buffer, size_t* used) {
    static constinit uint64_t calls = 0;
    log_call(self, 11, "XAsyncGetResult", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(b), reinterpret_cast<uint64_t>(identity), size);
    return async_get_result(b, identity, size, buffer, used);
}

} // namespace

// ---- The async contract, for this DLL's providers -------------------------------------------

HRESULT async_begin(AsyncBlock* b, void* context, const void* identity, const char* name,
                    AsyncProvider provider) {
    if (b == nullptr || provider == nullptr)
        return kInvalidArg;
    Queue* q = b->queue != nullptr ? static_cast<Queue*>(b->queue) : &g_process_queue;
    if (!is_queue(q))
        return kInvalidArg;
    auto* s = static_cast<AsyncState*>(alloc(sizeof(AsyncState)));
    if (s == nullptr)
        return kOutOfMemory;
    queue_add_ref(q);
    *s = AsyncState{kAsyncMagic, 1, b, provider, context, identity, q, false, false};
    b->internal[1] = static_cast<uintptr_t>(static_cast<uint32_t>(kPending));
    b->internal[2] = 0;
    b->internal[3] = kFlagBegun;
    __atomic_store_n(&b->internal[0], reinterpret_cast<uintptr_t>(s), __ATOMIC_RELEASE);
    static constinit uint64_t begun = 0;
    const uint64_t n = rt::bump(&begun);
    if (rt::should_log(n, 16))
        Line()
            .str("xgameruntime: async begin #")
            .dec(n)
            .str(" ")
            .str(name != nullptr ? name : "?")
            .kv("block", reinterpret_cast<uint64_t>(b))
            .kv("queue", reinterpret_cast<uint64_t>(q))
            .kv("work_mode", mode_of(q->target[0]))
            .kv("completion_mode", mode_of(q->target[1]))
            .emit();
    const HRESULT hr = call_provider(s, kOpBegin);
    if (hr < 0) {
        // A failed Begin is the caller's error: the call ends without a completion callback.
        AcquireSRWLockExclusive(&g_lock);
        s->completed = true;
        __atomic_store_n(&b->internal[1], static_cast<uintptr_t>(static_cast<uint32_t>(hr)),
                         __ATOMIC_RELEASE);
        WakeAllConditionVariable(&g_cv);
        ReleaseSRWLockExclusive(&g_lock);
        cleanup(s);
        return hr;
    }
    return kOk;
}

HRESULT async_schedule(AsyncBlock* b, uint32_t delay) {
    AsyncState* s = b != nullptr ? state_of(b) : nullptr;
    if (s == nullptr)
        return kInvalidArg;
    if (delay != 0)
        rt::stub("xgameruntime.dll", "XAsyncSchedule (delay not implemented)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(b), delay, 0, 0);
    __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED);
    const HRESULT hr = submit(s->queue, 0, s, &do_work);
    if (hr < 0)
        state_release(s);
    return hr;
}

void async_complete(AsyncBlock* b, HRESULT hr, size_t required) {
    AsyncState* s = b != nullptr ? state_of(b) : nullptr;
    if (s == nullptr || hr == kPending)
        return;
    AcquireSRWLockExclusive(&g_lock);
    const bool first = !s->completed;
    s->completed = true;
    if (first) {
        b->internal[2] = hr < 0 ? 0 : required;
        __atomic_store_n(&b->internal[1], static_cast<uintptr_t>(static_cast<uint32_t>(hr)),
                         __ATOMIC_RELEASE);
        WakeAllConditionVariable(&g_cv);
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!first)
        return;
    const bool callback = b->callback != nullptr;
    if (callback)
        __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED);
    if (hr < 0 || required == 0)
        cleanup(s);
    if (callback && submit(s->queue, 1, s, &completion_callback) < 0)
        state_release(s);
}

HRESULT async_get_result(AsyncBlock* b, const void* identity, size_t size, void* buffer,
                         size_t* used) {
    if (used != nullptr)
        *used = 0;
    if (b == nullptr || (b->internal[3] & kFlagBegun) == 0)
        return kInvalidArg; // never begun: there is no status to report
    const HRESULT status = status_of(b);
    if (status < 0)
        return status;
    AsyncState* s = state_of(b);
    if (s != nullptr && s->identity != identity)
        return kInvalidArg;
    const size_t required = b->internal[2];
    if (required == 0 || s == nullptr)
        return status;
    if (size < required || buffer == nullptr)
        return static_cast<HRESULT>(0x8007007A); // E_NOT_SUFFICIENT_BUFFER
    const HRESULT hr = call_provider(s, kOpGetResult, required, buffer);
    if (hr >= 0 && used != nullptr)
        *used = required;
    cleanup(s);
    return hr;
}

void setup_task_queue(void** vt) {
    vt[3] = reinterpret_cast<void*>(&m_get_status);
    vt[4] = reinterpret_cast<void*>(&m_get_result_size);
    vt[5] = reinterpret_cast<void*>(&m_cancel);
    vt[6] = reinterpret_cast<void*>(&m_run);
    vt[7] = reinterpret_cast<void*>(&m_begin);
    vt[9] = reinterpret_cast<void*>(&m_schedule);
    vt[10] = reinterpret_cast<void*>(&m_complete);
    vt[11] = reinterpret_cast<void*>(&m_get_result);
    vt[12] = reinterpret_cast<void*>(&queue_create);
    vt[13] = reinterpret_cast<void*>(&queue_create_composite);
    vt[14] = reinterpret_cast<void*>(&queue_get_port);
    vt[15] = reinterpret_cast<void*>(&queue_duplicate);
    vt[16] = reinterpret_cast<void*>(&queue_dispatch);
    vt[17] = reinterpret_cast<void*>(&queue_close);
    vt[18] = reinterpret_cast<void*>(&queue_submit);
    vt[19] = reinterpret_cast<void*>(&queue_submit_delayed);
    vt[25] = reinterpret_cast<void*>(&process_queue);
    vt[29] = reinterpret_cast<void*>(&check_thread);
}

} // namespace xgr
