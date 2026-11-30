// Queue and status ABI from Microsoft's SimpleDirectStorageCombo emulation header.
// Factory slot 10 takes the extended descriptor, including the auto-submit option.
//
// Interface contract (GDK reference, learn.microsoft.com .../system/dstorage, read 2026-11-28):
// IDStorageFactoryX::CreateQueue(const DSTORAGE_QUEUE_DESC*, REFIID, void**) and
// IDStorageFactoryX2::CreateQueue1(const DSTORAGE_QUEUE_DESC1*, REFIID, void**), riid "such as
// __uuidof(IDStorageQueueX2)"; IDStorageQueueX <- IDStorageQueueX1 (+EnqueueSetEvent) <-
// IDStorageQueueX2 (+Query1). The reference gives no IID values. Queue IIDs accepted:
//   3c02cb0c-c050-4195-99a1-a1ce94ba33c5  what the title passes to CreateQueue1 (exe 0x1462fc7f8,
//       stored next to the factory, status and file IIDs it uses; the only queue IID in the
//       package). Most likely IDStorageQueueX2 (the documented example), possibly X1: ASSUMED.
//   a3f6649a-8c2c-4b3a-8b6e-10186a04b9bc  from the emulation header (storage agent); not in the
//       package, kept for its fixtures.
// The queue object implements the base IDStorageQueueX methods; EnqueueSetEvent and Query1 (the
// derived interfaces' slots) remain diagnostic stubs until the title calls them. Refusals of
// CreateQueue/CreateQueue1/CreateStatusArray are logged (the title asserts on them: boot
// boot2-20261128T015612Z-dbgout1, int3 at exe+0x28c95ce after E_NOINTERFACE).
#include "storage.hpp"

extern "C" {
__declspec(dllimport) void* CreateThread(void*, size_t, rt::DWORD (*)(void*), void*, rt::DWORD,
                                         rt::DWORD*);
__declspec(dllimport) rt::DWORD WaitForSingleObject(void*, rt::DWORD);
__declspec(dllimport) rt::BOOL CloseHandle(void*);
__declspec(dllimport) rt::DWORD GetLastError();
__declspec(dllimport) int QueryPerformanceCounter(int64_t*);
__declspec(dllimport) int QueryPerformanceFrequency(int64_t*);
struct XcrdMemInfo {
    void* base;
    void* allocation_base;
    rt::DWORD allocation_protect;
    uint16_t partition;
    size_t region_size;
    rt::DWORD state, protect, type;
};
__declspec(dllimport) size_t VirtualQuery(const void*, XcrdMemInfo*, size_t);
}

namespace ds {
namespace {
constexpr auto kQueueIid = rt::guid("a3f6649a-8c2c-4b3a-8b6e-10186a04b9bc"); // emulation header
constexpr auto kQueueTitleIid = rt::guid("3c02cb0c-c050-4195-99a1-a1ce94ba33c5"); // the title's
bool queue_iid(const void* iid) {
    return iid && (rt::same(iid, kQueueIid) || rt::same(iid, kQueueTitleIid));
}
constexpr auto kStatusIid = rt::guid("cd66d752-2786-44f7-9070-e2a6fdad3f1b");
constexpr HRESULT kPending = static_cast<HRESULT>(0x8000000a);
constexpr HRESULT kAborted = static_cast<HRESULT>(0x80004004);
constexpr rt::DWORD kInfinite = 0xffffffff;
constinit void* queue_vt[kSlots]{};
constinit void* status_vt[kSlots]{};

struct Status {
    Object header;
    uint32_t refs;
    uint32_t capacity;
    HRESULT* entries;
};

uint32_t release_status(Status* s) {
    auto refs = __atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs)
        HeapFree(GetProcessHeap(), 0, s);
    return refs;
}

HRESULT result(Status* s, uint32_t index) {
    return index < s->capacity ? __atomic_load_n(s->entries + index, __ATOMIC_ACQUIRE)
                               : kInvalidArg;
}

bool complete(Status* s, uint32_t index) {
    return result(s, index) != kPending;
}

HRESULT create_status(Object*, uint32_t capacity, const char*, const void* iid, void** out) {
    if (!out)
        return kPointer;
    *out = nullptr;
    if (!capacity) {
        rt::Line().str("XCRDAPI.dll: CreateStatusArray capacity 0 -> E_INVALIDARG").emit();
        return kInvalidArg;
    }
    if (!iid || !rt::same(iid, kStatusIid)) {
        rt::Line()
            .str("XCRDAPI.dll: CreateStatusArray iid=")
            .guid(iid)
            .str(" unknown -> E_NOINTERFACE")
            .emit();
        return kNoInterface;
    }
    auto* s = static_cast<Status*>(HeapAlloc(GetProcessHeap(), 8 /* zero memory */,
                                             sizeof(Status) + size_t{capacity} * sizeof(HRESULT)));
    if (!s)
        return kOutOfMemory;
    *s = {{status_vt, "XCRDAPI.dll", "dstorage-status", &kStatusIid},
          1,
          capacity,
          reinterpret_cast<HRESULT*>(s + 1)};
    *out = s;
    return kOk;
}

struct Desc {
    uint64_t source_type;
    uint16_t capacity;
    int8_t priority;
    const char* name;
};
struct Desc1 {
    Desc base;
    uint64_t options;
};
static_assert(sizeof(Desc) == 24 && sizeof(Desc1) == 32);

struct Command {
    Request read;
    File* file;     // retained for file reads
    Status* status; // retained for markers
    uint32_t index;
    bool canceled;
    bool file_io;
    HRESULT validation;
    int64_t enqueued; // QPC ticks
};

// True when [p, p + bytes) is committed and writable now. A request whose destination is not
// (the title evicted or never mapped those pages) fails with ERROR_INVALID_ADDRESS instead of
// faulting the worker: the console's DMA would fault the request, not the process (ASSUMED).
bool writable(const void* p, uint64_t bytes) {
    const auto* cur = static_cast<const uint8_t*>(p);
    const auto* end = cur + bytes;
    while (cur < end) {
        XcrdMemInfo m{};
        if (VirtualQuery(cur, &m, sizeof m) == 0 || m.state != 0x1000 /* MEM_COMMIT */)
            return false;
        const rt::DWORD prot = m.protect & 0xff;
        if ((m.protect & 0x100) != 0 || !(prot == 0x04 || prot == 0x08 || prot == 0x40 || prot == 0x80))
            return false;
        cur = static_cast<const uint8_t*>(m.base) + m.region_size;
    }
    return true;
}
constexpr HRESULT kInvalidAddress = static_cast<HRESULT>(0x800701E7); // ERROR_INVALID_ADDRESS

struct Queue {
    Object header;
    uint32_t refs;
    unsigned capacity;
    bool memory_source;
    bool auto_submit;
    Command* ring;
    void* thread;
    void* lock;
    void* changed;
    unsigned head;
    unsigned count;
    unsigned submitted; // prefix of ring that the worker may take
    bool active;
    bool closing;
};

rt::DWORD worker(void* arg) {
    auto* q = static_cast<Queue*>(arg);
    HRESULT first_error = kOk;
    AcquireSRWLockExclusive(&q->lock);
    for (;;) {
        while (!q->submitted && !q->closing)
            SleepConditionVariableSRW(&q->changed, &q->lock, kInfinite, 0);
        if (!q->count && q->closing)
            break;
        bool discard = q->closing;
        Command c = q->ring[q->head];
        q->head = (q->head + 1) % q->capacity;
        --q->count;
        if (q->submitted)
            --q->submitted;
        q->active = true;
        ReleaseSRWLockExclusive(&q->lock);

        if (c.status) {
            __atomic_store_n(c.status->entries + c.index, discard ? kAborted : first_error,
                             __ATOMIC_RELEASE);
            first_error = kOk;
            release_status(c.status);
        } else if (!c.canceled && !discard) {
            HRESULT hr = c.validation;
            if (hr == kOk && c.read.destination != nullptr &&
                !writable(c.read.destination, c.read.destination_size)) {
                hr = kInvalidAddress;
                static constinit int64_t freq = 0;
                if (freq == 0)
                    QueryPerformanceFrequency(&freq);
                int64_t now = 0;
                QueryPerformanceCounter(&now);
                rt::Line()
                    .str("XCRDAPI.dll: request destination not mapped: request failed (not executed)")
                    .kv("destination", reinterpret_cast<uint64_t>(c.read.destination))
                    .kv("bytes", c.read.destination_size)
                    .kv("page_offset", c.read.destination_page_offset)
                    .kv("tag", c.read.tag)
                    .kv("options", c.read.options)
                    .kv("age_ms", static_cast<uint64_t>((now - c.enqueued) * 1000 / freq))
                    .emit();
            } else if (hr == kOk) {
                hr = execute(c.read, q->memory_source);
            }
            if (hr != kOk && first_error == kOk) {
                first_error = hr;
                rt::Line()
                    .str("XCRDAPI.dll: request failed")
                    .kv("hr", static_cast<uint32_t>(hr))
                    .kv("source_size", c.read.source_size)
                    .kv("destination_size", c.read.destination_size)
                    .kv("options", c.read.options)
                    .kv(q->memory_source ? "source" : "file",
                        reinterpret_cast<uint64_t>(c.read.source))
                    .kv("offset", c.read.offset)
                    .kv("destination", reinterpret_cast<uint64_t>(c.read.destination))
                    .emit();
            }
        }
        if (c.file_io)
            end_file_io(c.file);
        if (c.file)
            file_release(c.file);
        AcquireSRWLockExclusive(&q->lock);
        q->active = false;
        WakeAllConditionVariable(&q->changed);
    }
    ReleaseSRWLockExclusive(&q->lock);
    return 0;
}

// Account for I/O before Submit returns so explicit file Close can wait without
// depending on a future Submit for requests that are only enqueued.
void submit_locked(Queue* q) {
    while (q->submitted < q->count) {
        Command& c = q->ring[(q->head + q->submitted++) % q->capacity];
        if (c.file && !c.canceled) {
            c.file_io = begin_file_io(c.file);
            if (!c.file_io)
                c.validation = static_cast<HRESULT>(0x80070006);
        }
    }
    WakeAllConditionVariable(&q->changed);
}

void enqueue(Queue* q, Command c) {
    AcquireSRWLockExclusive(&q->lock);
    while (!q->closing && q->count + q->active >= q->capacity - 1)
        SleepConditionVariableSRW(&q->changed, &q->lock, kInfinite, 0);
    if (q->closing) {
        if (c.status)
            __atomic_store_n(c.status->entries + c.index, kAborted, __ATOMIC_RELEASE);
        ReleaseSRWLockExclusive(&q->lock);
        if (c.status)
            release_status(c.status);
        if (c.file)
            file_release(c.file);
        return;
    }
    if (c.status)
        __atomic_store_n(c.status->entries + c.index, kPending, __ATOMIC_RELEASE);
    q->ring[(q->head + q->count) % q->capacity] = c;
    ++q->count;
    if (q->auto_submit && q->count - q->submitted >= q->capacity / 2) {
        submit_locked(q);
    }
    ReleaseSRWLockExclusive(&q->lock);
}

void enqueue_read(Queue* q, const Request* r) {
    Command c{};
    QueryPerformanceCounter(&c.enqueued);
    if (!r) {
        c.validation = kInvalidArg;
    } else {
        c.read = *r;
        if (!q->memory_source && !(r->options & kMemory) && r->source) {
            auto* file = static_cast<File*>(r->source);
            if (file->header.vtable == g_vt_file) {
                add_ref(file);
                c.file = file;
            } else {
                c.validation = kInvalidArg;
            }
        }
    }
    enqueue(q, c);
}

void enqueue_status(Queue* q, Status* s, uint32_t index) {
    Command c{};
    if (s && s->header.vtable == status_vt && index < s->capacity) {
        add_ref(s);
        c.status = s;
        c.index = index;
    } else {
        c.validation = kInvalidArg;
    }
    enqueue(q, c);
}

void submit(Queue* q) {
    AcquireSRWLockExclusive(&q->lock);
    if (!q->closing)
        submit_locked(q);
    ReleaseSRWLockExclusive(&q->lock);
}

void cancel(Queue* q, uint64_t mask, uint64_t value) {
    AcquireSRWLockExclusive(&q->lock);
    unsigned marked = 0;
    for (unsigned n = 0; n < q->count; ++n) {
        auto& c = q->ring[(q->head + n) % q->capacity];
        if (!c.status && (c.read.tag & mask) == value && !c.canceled) {
            c.canceled = true;
            ++marked;
        }
    }
    const bool running = q->active;
    ReleaseSRWLockExclusive(&q->lock);
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 16))
        rt::Line().str("XCRDAPI.dll: CancelRequestsWithTag").kv("mask", mask).kv("value", value)
            .kv("marked", marked).kv("one_running", running ? 1 : 0).emit();
}

void close_queue(Queue* q) {
    AcquireSRWLockExclusive(&q->lock);
    q->closing = true;
    WakeAllConditionVariable(&q->changed);
    ReleaseSRWLockExclusive(&q->lock);
    WaitForSingleObject(q->thread, kInfinite);
}

uint32_t release_queue(Queue* q) {
    auto refs = __atomic_sub_fetch(&q->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs) {
        close_queue(q);
        CloseHandle(q->thread);
        unregister_storage_object();
        HeapFree(GetProcessHeap(), 0, q);
    }
    return refs;
}

HRESULT create(const Desc* d, uint64_t options, const void* iid, void** out) {
    if (!out)
        return kPointer;
    *out = nullptr;
    if (!queue_iid(iid)) {
        rt::Line()
            .str("XCRDAPI.dll: CreateQueue iid=")
            .guid(iid)
            .str(" unknown -> E_NOINTERFACE")
            .emit();
        return kNoInterface;
    }
    const char* bad = !d                                        ? "no descriptor"
                      : d->source_type > 1                      ? "source type"
                      : d->capacity < 128 || d->capacity > 8192 ? "capacity outside 128..8192"
                      : d->priority < -1 || d->priority > 2     ? "priority"
                      : d->source_type && d->priority != 2 ? "memory source needs realtime priority"
                      : options > 1                        ? "options"
                                                           : nullptr;
    static constinit uint64_t calls = 0;
    if (bad != nullptr || rt::should_log(rt::bump(&calls), 16)) {
        rt::Line l;
        l.str("XCRDAPI.dll: CreateQueue");
        if (d != nullptr)
            l.kv("source", d->source_type)
                .kv("capacity", d->capacity)
                .kv("priority", static_cast<uint32_t>(static_cast<int32_t>(d->priority)))
                .str(" name=\"")
                .str(d->name ? d->name : "")
                .str("\"");
        l.kv("options", options).str(bad ? " -> E_INVALIDARG: " : "").str(bad ? bad : "").emit();
    }
    if (bad != nullptr)
        return kInvalidArg;
    auto* q = static_cast<Queue*>(
        HeapAlloc(GetProcessHeap(), 0, sizeof(Queue) + d->capacity * sizeof(Command)));
    if (!q)
        return kOutOfMemory;
    *q = {};
    q->header = {queue_vt, "XCRDAPI.dll", "dstorage-queue",
                 rt::same(iid, kQueueTitleIid) ? &kQueueTitleIid : &kQueueIid};
    q->refs = 1;
    q->capacity = d->capacity;
    q->memory_source = d->source_type == 1;
    q->auto_submit = options == 0;
    q->ring = reinterpret_cast<Command*>(q + 1);
    if (!register_storage_object(!q->memory_source)) {
        rt::Line()
            .str("XCRDAPI.dll: CreateQueue refused: file queue with a zero staging buffer")
            .emit();
        HeapFree(GetProcessHeap(), 0, q);
        return kInvalidArg;
    }
    q->thread = CreateThread(nullptr, 0, worker, q, 0, nullptr);
    if (!q->thread) {
        HRESULT hr = from_win32(GetLastError());
        unregister_storage_object();
        HeapFree(GetProcessHeap(), 0, q);
        return hr;
    }
    *out = q;
    return kOk;
}

// The queue answers IUnknown and every queue IID (IDStorageQueueX2 derives from X1 and X).
HRESULT query_queue(Queue* q, const void* iid, void** out) {
    if (!out)
        return kPointer;
    *out = nullptr;
    if (!iid || !(rt::same(iid, rt::kIUnknown) || queue_iid(iid))) {
        rt::Line()
            .str("XCRDAPI.dll: dstorage-queue.QueryInterface iid=")
            .guid(iid)
            .str(" -> E_NOINTERFACE")
            .emit();
        return kNoInterface;
    }
    add_ref(q);
    *out = q;
    return kOk;
}

HRESULT create_queue(Object*, const Desc* desc, const void* iid, void** out) {
    return create(desc, 0, iid, out);
}
HRESULT create_queue1(Object*, const Desc1* desc, const void* iid, void** out) {
    return create(desc ? &desc->base : nullptr, desc ? desc->options : 0, iid, out);
}
} // namespace

void setup_queues(void** factory) {
    factory[3] = reinterpret_cast<void*>(&create_queue);
    factory[5] = reinterpret_cast<void*>(&create_status);
    factory[10] = reinterpret_cast<void*>(&create_queue1);
    init_vtable(queue_vt);
    queue_vt[0] = reinterpret_cast<void*>(&query_queue);
    queue_vt[1] = reinterpret_cast<void*>(&add_ref<Queue>);
    queue_vt[2] = reinterpret_cast<void*>(&release_queue);
    queue_vt[3] = reinterpret_cast<void*>(&enqueue_read);
    queue_vt[4] = reinterpret_cast<void*>(&enqueue_status);
    queue_vt[6] = reinterpret_cast<void*>(&submit);
    queue_vt[7] = reinterpret_cast<void*>(&cancel);
    queue_vt[8] = reinterpret_cast<void*>(&close_queue);
    init_vtable(status_vt);
    status_vt[0] = reinterpret_cast<void*>(&query<Status>);
    status_vt[1] = reinterpret_cast<void*>(&add_ref<Status>);
    status_vt[2] = reinterpret_cast<void*>(&release_status);
    status_vt[3] = reinterpret_cast<void*>(&complete);
    status_vt[4] = reinterpret_cast<void*>(&result);
}
} // namespace ds
