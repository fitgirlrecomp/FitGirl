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
//   XApuEnqueueCommand(connection, const void* command, UINT32 queue) -> HRESULT: four call sites
//   (boot s16, after the A press at the account picker), all with queue 0, a command built on the
//   stack and the result ignored. Commands begin {u32 type, u32 slot} where slot is the title's
//   APU slot index (0..0xff, from its own free list):
//     type 1 (exe+0x144ee9920): open a slot; +0x8 = 0, +0x18 = a parameter of the caller.
//     type 2 (exe+0x144f20900): close the slot; +0x8 = 0.
//     type 3 (exe+0x144f20ad0): one packet: input copied into the 640-byte record of the slot,
//            +0x24 = 0x3c0 (960: a 20 ms frame at 48 kHz), +0x2c = record address, +0x28 = packet
//            bytes, +0x38 = the slot's 0x1e00-byte output block, +0x34 = 0xf00 * channels, +0x1c
//            a float rate. The shape of a compressed-audio frame decode (HYPOTHESIS: Opus, whose
//            standard frame is 960 samples at 48 kHz).
//     type 5 (exe+0x140048390): +0x8 = 0, +0xc = 4.
//   The audio processor is NOT emulated: a command is validated, counted and logged, then left
//   unexecuted; no result is ever produced (XApuGetResultCount stays 0), so the title sees an
//   APU that has not completed anything. S_OK means "queued", which is what happened.
//
// XApuDequeueResult and XApuDisconnect are diagnostic stops until the title's use of each is
// examined.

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
        Line().str("xapu.dll: XApuGetResultCount #").dec(n).kv("queue", queue).str(" -> 0 (no command executed: none ever completes)").emit();
    return 0;
}

HRESULT XApuEnqueueCommand(const void* connection, const uint32_t* command, uint32_t queue) {
    if (connection != &g_connection || g_connection.magic != kConnectionMagic)
        rt::stub("xapu.dll", "XApuEnqueueCommand (not our connection)", __builtin_return_address(0),
                 reinterpret_cast<uint64_t>(connection), reinterpret_cast<uint64_t>(command), queue, 0);
    if (command == nullptr)
        return kPointer;
    if (queue != 0)
        rt::stub("xapu.dll", "XApuEnqueueCommand (queue other than 0)", __builtin_return_address(0),
                 reinterpret_cast<uint64_t>(connection), reinterpret_cast<uint64_t>(command), queue, 0);
    // Per command type (0..7; anything else is counted in the last entry).
    static constinit uint64_t by_type[9] = {};
    const uint32_t type = command[0];
    const uint64_t n = __atomic_add_fetch(&by_type[type < 8 ? type : 8], 1, __ATOMIC_RELAXED);
    if (rt::should_log(n, 4)) {
        Line l;
        l.str("xapu.dll: XApuEnqueueCommand type ").dec(type).str(" #").dec(n)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .str(" (queued, NOT executed: no audio processor) words:");
        // Type 2 is 12 bytes; the others are larger (type 3 reaches +0x40).
        const unsigned words = type == 2 ? 3 : 16;
        for (unsigned i = 0; i < words; ++i)
            l.str(" ").hex_digits(command[i], 8);
        l.emit();
    }
    return kOk;
}

} // extern "C"

RT_STUB("xapu.dll", XApuDequeueResult)
RT_STUB("xapu.dll", XApuDisconnect)
