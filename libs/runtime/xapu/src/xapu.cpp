// xapu.dll: the title's direct audio-processor command interface (XApuConnect, XApuEnqueueCommand,
// XApuDequeueResult, XApuGetResultCount, XApuDisconnect). Our own implementation (MIT), PE32+
// with no CRT. No public reference describes it beyond the names; what is here comes from the
// title's call sites (authorized disassembly, boot s12):
//
//   XApuConnect(void* info16, void** shared, HANDLE* connection) -> HRESULT. The title zeroes the
//   16-byte `info` and never reads it; it keeps `*connection` as the first argument of the other
//   calls and uses `*shared` as the base of a region it writes: 640-byte records at
//   base + i * 640 and 0x1e00-byte blocks at base + 0x14000 + i * 0x1e00 (an index from its own
//   tables). A failure is fatal to the title (int3 right after the call).
//
// Implemented: XApuConnect gives a connection handle and a zeroed 4 MiB shared region (the
// title's indexing suggests about 1 MiB: 128 records then 128 blocks; HYPOTHESIS) followed by a
// no-access page, so an access past it faults instead of corrupting other memory. `info` is left
// zero. Nothing consumes the region: no audio is produced.
//
//   XApuGetResultCount(connection, UINT32 queue) -> UINT32: the title (its audio update, boot s12)
//   calls it with queue 0 and dequeues that many results. Results come from enqueued commands;
//   none has been enqueued or executed here, so the answer is the number of completed commands
//   not yet dequeued: 0 (a counter that XApuEnqueueCommand will feed once it is implemented).
//
// XApuEnqueueCommand, XApuDequeueResult and XApuDisconnect are diagnostic stops until the
// title's use of each is examined.

#include <stdint.h>

#include <rt/diag.hpp>

using rt::DWORD;
using rt::Line;

extern "C" {
__declspec(dllimport) void* VirtualAlloc(void*, size_t, DWORD, DWORD);
}

namespace {

using HRESULT = int32_t;
constexpr HRESULT kOk = 0;
constexpr HRESULT kPointer = static_cast<HRESULT>(0x80004003);
constexpr HRESULT kOutOfMemory = static_cast<HRESULT>(0x8007000E);
constexpr size_t kSharedBytes = 4u << 20;
constexpr size_t kPage = 0x1000;

constexpr uint32_t kConnectionMagic = 0x55504158; // "XAPU"
struct Connection {
    uint32_t magic;
    uint8_t* shared;
};
constinit Connection g_connection{};
constinit bool g_connected = false;

} // namespace

extern "C" {

rt::BOOL __stdcall _DllMainCRTStartup(void*, DWORD, void*) {
    return 1;
}

HRESULT XApuConnect(void* info, void** shared, void** connection) {
    void* caller = __builtin_return_address(0);
    if (shared == nullptr || connection == nullptr)
        return kPointer;
    if (g_connected)
        rt::stub("xapu.dll", "XApuConnect (second connection)", caller,
                 reinterpret_cast<uint64_t>(info), reinterpret_cast<uint64_t>(shared),
                 reinterpret_cast<uint64_t>(connection), 0);
    // Reserve the region plus a guard page; commit the region only (VirtualAlloc zeroes it).
    auto* base = static_cast<uint8_t*>(VirtualAlloc(nullptr, kSharedBytes + kPage, 0x2000, 0x01));
    if (base == nullptr || VirtualAlloc(base, kSharedBytes, 0x1000, 0x04) == nullptr)
        return kOutOfMemory;
    g_connection = Connection{kConnectionMagic, base};
    g_connected = true;
    *shared = base;
    *connection = &g_connection;
    Line()
        .str("xapu.dll: XApuConnect")
        .kv("info", reinterpret_cast<uint64_t>(info))
        .kv("shared", reinterpret_cast<uint64_t>(base))
        .kv("bytes", kSharedBytes)
        .kv("connection", reinterpret_cast<uint64_t>(&g_connection))
        .kv("caller", reinterpret_cast<uint64_t>(caller))
        .str(" (nothing consumes the region: no audio output)")
        .emit();
    return kOk;
}

uint32_t XApuGetResultCount(const void* connection, uint32_t queue) {
    if (connection != &g_connection || g_connection.magic != kConnectionMagic)
        rt::stub("xapu.dll", "XApuGetResultCount (not our connection)", __builtin_return_address(0),
                 reinterpret_cast<uint64_t>(connection), queue, 0, 0);
    static constinit uint64_t calls = 0;
    const uint64_t n = __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
    if (rt::should_log(n, 4))
        Line().str("xapu.dll: XApuGetResultCount #").dec(n).kv("queue", queue).str(" -> 0 (no command executed)").emit();
    return 0;
}

} // extern "C"

RT_STUB("xapu.dll", XApuDequeueResult)
RT_STUB("xapu.dll", XApuDisconnect)
RT_STUB("xapu.dll", XApuEnqueueCommand)
