// AcpHal.dll: the console's audio co-processor HAL, as the title imports it (by name):
//   ApuCreateHeap, ApuAlloc, ApuFree, ApuMapApuAddress, ApuMapVirtualAddress,
//   ApuIsVirtualAddressValid (APU memory: apu.h), AcpHalCreate, AcpHalAllocateShapeContexts,
//   AcpHalReleaseShapeContexts (acphal.h). Our own implementation (MIT), PE32+ with no CRT, from
//   the public Xbox GDK reference; the reference projects studied (VIctory, GPL-3) were not copied.
//
// APU memory (implemented): one heap per process, the cached and non-cached sizes of
// ApuCreateHeap reserved and committed up front as one host range. The title's call (boot s12)
// asks for 0x1c700000 cached and 0x226e00 non-cached bytes. A non-cached size of 0 means the
// documented default of about 1 MB (1 MiB here). The first APU method called before ApuCreateHeap
// creates the documented implicit heap (64 MiB cached, 1 MiB non-cached). Blocks come from the
// whole range: which numeric ApuAlloc flag means cached is not established, and on this machine
// both kinds are the same host memory; the flags are logged. The APU address of host byte p is
// kApuBase + (p - range start), a 32-bit value.
//
// Not implemented (diagnostic stops, exit 86): a second ApuCreateHeap (APU_E_HEAP_ALREADY_ALLOCATED's
// value is not known here), the SHAPE context arrays, AcpHalCreate and its IAcpHal, and the heap
// state query. The boot shows their arguments when the title reaches them.

#include <stdint.h>

#include <acphal/apu_heap.hpp>
#include <rt/com.hpp>
#include <rt/diag.hpp>

using rt::DWORD;
using rt::Line;

extern "C" {
__declspec(dllimport) void* VirtualAlloc(void*, size_t, DWORD, DWORD);
__declspec(dllimport) void AcquireSRWLockExclusive(void**);
__declspec(dllimport) void ReleaseSRWLockExclusive(void**);
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, DWORD, size_t);
}

namespace {

using HRESULT = int32_t;
constexpr HRESULT kOk = 0;
constexpr HRESULT kInvalidArg = static_cast<HRESULT>(0x80070057);
constexpr HRESULT kOutOfMemory = static_cast<HRESULT>(0x8007000E);

constexpr uint32_t kApuBase = 0x10000; // 64 KiB aligned like the host range; never 0
constexpr uint32_t kDefaultNonCached = 1u << 20;
constexpr uint32_t kImplicitCached = 64u << 20;
constexpr uint32_t kMaxBlocks = 1u << 16;

constinit void* g_lock = nullptr;
constinit acphal::ApuHeap g_heap{};
constinit uint8_t* g_host = nullptr;
constinit uint64_t g_allocs = 0, g_failures = 0;

// Under the lock. False when the memory cannot be had.
bool create_locked(uint32_t cached, uint32_t non_cached, void* caller, const char* how) {
    const uint64_t total = uint64_t{cached} + (non_cached != 0 ? non_cached : kDefaultNonCached);
    if (total + kApuBase > 0xffffffffull)
        return false;
    auto* blocks = static_cast<acphal::ApuBlock*>(
        HeapAlloc(GetProcessHeap(), 0, sizeof(acphal::ApuBlock) * kMaxBlocks));
    auto* host = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, total, 0x3000 /* MEM_COMMIT | MEM_RESERVE */, 0x04 /* RW */));
    Line()
        .str("AcpHal.dll: APU heap (")
        .str(how)
        .str(")")
        .kv("cached", cached)
        .kv("non_cached", non_cached)
        .kv("bytes", total)
        .kv("host", reinterpret_cast<uint64_t>(host))
        .kv("apu_base", kApuBase)
        .kv("caller", reinterpret_cast<uint64_t>(caller))
        .emit();
    if (blocks == nullptr || host == nullptr)
        return false;
    g_host = host;
    g_heap.init(kApuBase, static_cast<uint32_t>(total), blocks, kMaxBlocks);
    return true;
}

// Under the lock: the documented implicit heap when nothing created one yet.
bool ensure_locked(void* caller) {
    return g_heap.ready() || create_locked(kImplicitCached, kDefaultNonCached, caller, "implicit");
}

// Offset of a host address inside the range, or ~0.
uint64_t offset_of(const void* p) {
    const auto a = reinterpret_cast<uint64_t>(p), b = reinterpret_cast<uint64_t>(g_host);
    return g_host != nullptr && a >= b && a - b < g_heap.bytes() ? a - b : ~uint64_t{0};
}

struct Locked {
    Locked() { AcquireSRWLockExclusive(&g_lock); }
    ~Locked() { ReleaseSRWLockExclusive(&g_lock); }
};

} // namespace

extern "C" {

rt::BOOL __stdcall _DllMainCRTStartup(void*, DWORD, void*) {
    return 1;
}

HRESULT ApuCreateHeap(uint32_t cached, uint32_t non_cached) {
    void* caller = __builtin_return_address(0);
    if (cached == 0)
        return kInvalidArg;
    Locked lock;
    if (g_heap.ready())
        rt::stub("AcpHal.dll", "ApuCreateHeap (heap already allocated)", caller, cached,
                 non_cached, 0, 0);
    return create_locked(cached, non_cached, caller, "ApuCreateHeap") ? kOk : kOutOfMemory;
}

// ApuAlloc(void** virtualAddress, APU_ADDRESS* physicalAddress, UINT32 size, UINT32 alignment,
// UINT32 flags).
HRESULT ApuAlloc(void** va, uint32_t* apu, uint32_t size, uint32_t align, uint32_t flags) {
    void* caller = __builtin_return_address(0);
    if (va == nullptr)
        return kInvalidArg;
    *va = nullptr;
    if (apu != nullptr)
        *apu = 0;
    if (size == 0 || align < 4 || (align & (align - 1)) != 0)
        return kInvalidArg;
    Locked lock;
    if (!ensure_locked(caller))
        return kOutOfMemory;
    uint32_t offset = 0;
    const bool ok = g_heap.alloc(size, align, &offset);
    const uint64_t n = ok ? ++g_allocs : ++g_failures;
    if (rt::should_log(n, 16) || !ok)
        Line()
            .str(ok ? "AcpHal.dll: ApuAlloc #" : "AcpHal.dll: ApuAlloc FAILED (heap full) #")
            .dec(n)
            .kv("size", size)
            .kv("align", align)
            .kv("flags", flags)
            .kv("apu", ok ? kApuBase + offset : 0)
            .kv("used", g_heap.used())
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
    if (!ok)
        return kOutOfMemory;
    *va = g_host + offset;
    if (apu != nullptr)
        *apu = kApuBase + offset;
    return kOk;
}

void ApuFree(void* va) {
    Locked lock;
    const uint64_t off = offset_of(va);
    if (off == ~uint64_t{0} || !g_heap.free(static_cast<uint32_t>(off)))
        Line()
            .str("AcpHal.dll: ApuFree of an address ApuAlloc did not return")
            .kv("va", reinterpret_cast<uint64_t>(va))
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
}

// The APU address of any byte of a live block; 0 elsewhere.
uint32_t ApuMapVirtualAddress(const void* va) {
    Locked lock;
    const uint64_t off = offset_of(va);
    return off != ~uint64_t{0} && g_heap.live(off) ? kApuBase + static_cast<uint32_t>(off) : 0;
}

// The host address of an APU address inside a live block; null elsewhere.
void* ApuMapApuAddress(uint32_t apu) {
    Locked lock;
    if (!g_heap.ready() || apu < kApuBase)
        return nullptr;
    const uint64_t off = apu - kApuBase;
    return g_heap.live(off) ? g_host + off : nullptr;
}

// Valid: inside a live block, and its APU address a multiple of `align` (0 or 1: any).
bool ApuIsVirtualAddressValid(const void* va, uint32_t align) {
    Locked lock;
    const uint64_t off = offset_of(va);
    if (off == ~uint64_t{0} || !g_heap.live(off))
        return false;
    const uint64_t apu = kApuBase + off;
    return align <= 1 || (apu & (align - 1)) == 0;
}

// SHAPE_CONTEXTS (acphal.h; the public pages disagree on the layout after the counts). As the
// title's code reads it (boot s12, call site and the code after it): six UINT32 counts (SRC,
// EQ/Comp, FiltVol, DMA, XMA, PCM) at 0x00, six array pointers in the same order at 0x18, and
// their APU addresses (UINT32) at 0x48. The title asks for 350 XMA contexts and no other kind, and
// after the call clears count * 64 bytes at the XMA pointer: an XMA context is 64 bytes. The sizes
// of the other kinds are not established: a request for them stops with a diagnostic. The SRC =
// PCM + XMA rule of the reference is not enforced (the title's own request breaks it).
struct ShapeContexts {
    uint32_t count[6];
    void* array[6];
    uint32_t apu[6];
};
static_assert(sizeof(ShapeContexts) == 0x60);
constexpr uint32_t kXma = 4;
constexpr uint32_t kXmaContextBytes = 64;
constinit bool g_shape_allocated = false;

HRESULT AcpHalAllocateShapeContexts(ShapeContexts* c) {
    void* caller = __builtin_return_address(0);
    if (c == nullptr)
        return kInvalidArg;
    for (uint32_t k = 0; k < 6; ++k)
        if (k != kXma && c->count[k] != 0)
            rt::stub("AcpHal.dll", "AcpHalAllocateShapeContexts (context kind of unknown size)",
                     caller, k, c->count[k], 0, 0);
    Locked lock;
    if (g_shape_allocated)
        rt::stub("AcpHal.dll", "AcpHalAllocateShapeContexts (already allocated)", caller, 0, 0, 0,
                 0);
    if (!ensure_locked(caller))
        return kOutOfMemory;
    for (uint32_t k = 0; k < 6; ++k) {
        c->array[k] = nullptr;
        c->apu[k] = 0;
    }
    const uint32_t n = c->count[kXma];
    if (n != 0) {
        if (n > 0xffffffffu / kXmaContextBytes)
            return kInvalidArg;
        uint32_t offset = 0;
        if (!g_heap.alloc(n * kXmaContextBytes, 256, &offset))
            return kOutOfMemory;
        for (uint32_t i = 0; i < n * kXmaContextBytes; ++i)
            g_host[offset + i] = 0;
        c->array[kXma] = g_host + offset;
        c->apu[kXma] = kApuBase + offset;
    }
    g_shape_allocated = true;
    Line()
        .str("AcpHal.dll: AcpHalAllocateShapeContexts")
        .kv("xma", n)
        .kv("xma_array", reinterpret_cast<uint64_t>(c->array[kXma]))
        .kv("xma_apu", c->apu[kXma])
        .kv("caller", reinterpret_cast<uint64_t>(caller))
        .emit();
    return kOk;
}

// IAcpHal (acphal.h): Connect, Disconnect, SubmitCommand, GetNumMessages, PopMessage. It is not
// an IUnknown: boot s12 showed the title's first call on it at slot 0 with (this, 0x1000,
// 0x1000), Connect(numCommands, numMessages); answered by IUnknown::QueryInterface it wrote
// through 0x1000 and the title's handler swallowed the fault. Slot 0 is Connect; every other slot
// is a diagnostic slot until the title's call sites confirm it. One shared object.
constinit void* g_vt_acp[rt::com::kSlots] = {};
constinit uint32_t g_vt_acp_state = 0;
constinit rt::com::Object g_acp{g_vt_acp, "AcpHal.dll", "IAcpHal", nullptr};

constinit uint32_t g_commands = 0, g_messages = 0;
constinit bool g_connected = false;

// Connect(UINT32 numCommands, UINT32 numMessages): the command queue must have room (> 0); the
// message queue may be 0 when the title takes no messages. No command is executed yet: the
// queue exists, SubmitCommand is a diagnostic slot.
HRESULT acp_connect(rt::com::Object* self, uint32_t commands, uint32_t messages) {
    static constinit uint64_t calls = 0;
    rt::com::log_call(self, 0, "IAcpHal::Connect", &calls, __builtin_return_address(0), commands,
                      messages);
    if (commands == 0)
        return kInvalidArg;
    Locked lock;
    if (g_connected)
        rt::stub("AcpHal.dll", "IAcpHal::Connect (already connected)", __builtin_return_address(0),
                 commands, messages, 0, 0);
    g_commands = commands;
    g_messages = messages;
    g_connected = true;
    return kOk;
}

// Slot 2: SubmitCommand(command type, UINT64 commandId, UINT32 audioFrame, const void* data,
// notification) (argument order from the title's call site, boot s12: type 2, id 0xf0f0f0f0,
// frame 0xffffffff, data -> {0xc0}, 0). This layer has no audio co-processor: an accepted
// command is NOT executed, only logged and counted. Command types are accepted one by one as the
// title's use of each is examined (the reference that names them is not available to this
// project); any other type stops with a diagnostic. No completion message is produced yet.
// Type 5 (boot m1f, 380.7 s, 74 s after the legal terms): exe+0x1443a73e0(index) submits
// (5, id 0xf6f6f6f6, frame 0xffffffff, data -> {index}, 0), then sets its own record
// [0x149ae9938 + index * 0x20] + 0x10 = 2 and returns: nothing waits on the command there.
// Type 7 (boot a11, 453.6 s, 73 s after the legal terms): exe+0x1400925e0(index), on the path
// that resets its own state to -1, submits (7, id index + 1, frame 0xffffffff, data -> {index},
// 0), ignores the result and marks [0x149ae9938 + index * 0x20] + 0x10 = 0, + 0x18 = 1: as for
// type 5, nothing waits on the command.
constexpr uint32_t kAcceptedCommandTypes = 1u << 2 | 1u << 5 | 1u << 7;
constinit uint64_t g_commands_not_executed = 0;

HRESULT acp_submit(rt::com::Object* self, uint32_t type, uint64_t id, uint32_t frame,
                   const uint32_t* data, uint32_t notification) {
    void* caller = __builtin_return_address(0);
    if (!g_connected)
        rt::stub("AcpHal.dll", "IAcpHal::SubmitCommand before Connect", caller, type, id, frame, 0);
    if (type >= 32 || ((kAcceptedCommandTypes >> type) & 1) == 0)
        rt::stub("AcpHal.dll", "IAcpHal::SubmitCommand (command type not examined)", caller, type,
                 id, frame, reinterpret_cast<uint64_t>(data));
    const uint64_t n = __atomic_add_fetch(&g_commands_not_executed, 1, __ATOMIC_RELAXED);
    if (rt::should_log(n, 16))
        Line()
            .str("AcpHal.dll: IAcpHal::SubmitCommand NOT EXECUTED (no co-processor) #")
            .dec(n)
            .kv("type", type)
            .kv("id", id)
            .kv("frame", frame)
            .kv("data0", data != nullptr ? data[0] : 0)
            .kv("notification", notification)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
    (void)self;
    return kOk;
}

HRESULT AcpHalCreate(void** out) {
    static constinit uint64_t calls = 0;
    rt::com::init_vtable_once(g_vt_acp, &g_vt_acp_state, [](void** vt) {
        vt[0] = reinterpret_cast<void*>(&acp_connect);
        vt[1] = rt::com::diagnostic_slot(1);
        vt[2] = reinterpret_cast<void*>(&acp_submit);
    });
    rt::com::log_call(&g_acp, 0, "AcpHalCreate", &calls, __builtin_return_address(0),
                      reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kInvalidArg;
    *out = &g_acp;
    return kOk;
}

} // extern "C"

RT_STUB("AcpHal.dll", AcpHalReleaseShapeContexts)
RT_STUB("AcpHal.dll", ApuHeapGetState)
