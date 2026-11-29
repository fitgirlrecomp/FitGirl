// chad.dll: the console's audio DSP (block transforms such as convolution reverb on a
// co-processor), as the title imports it: XDspConnectWithMaximumStreamLimit, XDspActivate,
// XDspSubmitCommand, XDspDeactivate, XDspDisconnect. Our own implementation (MIT), PE32+ with no
// CRT. No public reference describes it beyond the names; the contract here comes from the
// title's call sites (authorized disassembly). VIctory (GPL-3) was studied, not copied.
//
// XDspConnectWithMaximumStreamLimit(void* base, UINT32 baseLength, UINT32 a, UINT32 maxStreams,
// UINT32 channels, void** dsp) -> HRESULT: confirmed at the call site (boot s12): base is the
// title's XMemAlloc'ed 0x60000-byte block, a = 30, maxStreams = 128, channels = 1 (on the stack),
// dsp = a field of the title's audio object; the title requires exactly S_OK. The meaning of
// `a` (an impulse-response length in seconds, per the reference study) is a hypothesis; it is
// only recorded. The connection is a handle of ours; nothing is processed (no DSP here).
// XDspActivate, XDspSubmitCommand, XDspDeactivate, XDspDisconnect: diagnostic stops until the
// title's use of each is examined.

#include <stdint.h>

#include <rt/diag.hpp>

using rt::DWORD;
using rt::Line;

namespace {

using HRESULT = int32_t;
constexpr HRESULT kOk = 0;
constexpr HRESULT kPointer = static_cast<HRESULT>(0x80004003);
constexpr HRESULT kInvalidArg = static_cast<HRESULT>(0x80070057);

constexpr uint32_t kDspMagic = 0x50534458; // "XDSP"
struct Dsp {
    uint32_t magic;
    uint32_t length, a, max_streams, channels;
    void* base;
};
constinit Dsp g_dsp{};
constinit bool g_connected = false;

} // namespace

extern "C" {

rt::BOOL __stdcall _DllMainCRTStartup(void*, DWORD, void*) {
    return 1;
}

HRESULT XDspConnectWithMaximumStreamLimit(void* base, uint32_t length, uint32_t a,
                                          uint32_t max_streams, uint32_t channels, void** dsp) {
    void* caller = __builtin_return_address(0);
    if (dsp == nullptr)
        return kPointer;
    if (base == nullptr || length == 0 || max_streams == 0 || channels == 0)
        return kInvalidArg;
    if (g_connected)
        rt::stub("chad.dll", "XDspConnectWithMaximumStreamLimit (second connection)", caller,
                 reinterpret_cast<uint64_t>(base), length, a, max_streams);
    g_dsp = Dsp{kDspMagic, length, a, max_streams, channels, base};
    g_connected = true;
    *dsp = &g_dsp;
    Line()
        .str("chad.dll: XDspConnectWithMaximumStreamLimit")
        .kv("base", reinterpret_cast<uint64_t>(base))
        .kv("length", length)
        .kv("a", a)
        .kv("max_streams", max_streams)
        .kv("channels", channels)
        .kv("dsp", reinterpret_cast<uint64_t>(&g_dsp))
        .kv("caller", reinterpret_cast<uint64_t>(caller))
        .str(" (no DSP: nothing is processed)")
        .emit();
    return kOk;
}

} // extern "C"

RT_STUB("chad.dll", XDspActivate)
RT_STUB("chad.dll", XDspDeactivate)
RT_STUB("chad.dll", XDspDisconnect)
RT_STUB("chad.dll", XDspSubmitCommand)
