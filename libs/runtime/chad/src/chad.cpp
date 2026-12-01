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
// XDspActivate(void* dsp, const void* params, void* out_a, void* out_b) -> HRESULT: from the
// title's wrapper exe+0x1411d4720 (boot a1 stop, after the legal terms): dsp is the connection
// at manager + 0x488 + index * 0x4c8; params is a stream description built on the stack
// (exe+0x14003b918: dword 1, a mode 0/2/8/10, 0x400, a channel count, a size / 4, a u64 address;
// exe+0x1443b3932 passes a constant 16-byte form); out_a / out_b are two 8-byte fields of the
// title's stream object (+0x68 / +0x70, or +0x30 / +0x38). The wrapper turns S_OK into a
// sequential stream id and anything else into -1, and both callers then take their failure path
// (stream not activated). Here: refused with E_FAIL, outputs untouched, since there is no DSP to
// run a stream on; what the outputs hold on the console is unknown.
// XDspSubmitCommand, XDspDeactivate, XDspDisconnect: diagnostic stops until the title's use of
// each is examined (only reached after a successful activation).

#include <stdint.h>

#include <rt/diag.hpp>

using rt::DWORD;
using rt::Line;

namespace {

using HRESULT = int32_t;
constexpr HRESULT kOk = 0;
constexpr HRESULT kPointer = static_cast<HRESULT>(0x80004003);
constexpr HRESULT kFail = static_cast<HRESULT>(0x80004005);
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

HRESULT XDspActivate(void* dsp, const uint32_t* params, void* out_a, void* out_b) {
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 16)) {
        Line ln;
        ln.str("chad.dll: XDspActivate #").dec(n)
            .kv("dsp", reinterpret_cast<uint64_t>(dsp))
            .kv("known", dsp == &g_dsp && g_dsp.magic == kDspMagic)
            .kv("out_a", reinterpret_cast<uint64_t>(out_a))
            .kv("out_b", reinterpret_cast<uint64_t>(out_b))
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)));
        if (params != nullptr) {
            ln.str(" params:");
            for (unsigned i = 0; i < 7; ++i)
                ln.str(" ").hex_digits(params[i], 8);
        }
        ln.str(" -> E_FAIL (no DSP: stream not activated)").emit();
    }
    return kFail;
}

} // extern "C"

RT_STUB("chad.dll", XDspDeactivate)
RT_STUB("chad.dll", XDspDisconnect)
RT_STUB("chad.dll", XDspSubmitCommand)
