// xgameruntime.dll: the GDK runtime that the title loads at startup. Our own implementation
// (MIT), PE32+ with no CRT.
//
// How the title uses it (disassembly of the working copy of game_scarlett_master.exe,
// authorized 2026-11-27; findings outside the repository in
// /home/raineri/GTA6/derived/FINDINGS-xgameruntime-2026-11-27.md):
//   - XGameRuntimeInitialize loads "xgameruntime.dll" with LoadLibraryExW, from System32,
//     or also from the application directory once an extra check passes. It resolves these
//     six exports and fails with 0x89240101 if QueryApiImpl, XErrorReport or
//     UninitializeApiImpl is missing, or if none of the three initializers exists.
//   - It prefers InitializeApiImplEx2(0x633600002712, 0x65f400001edd, flags, options), then
//     InitializeApiImplEx(same, same, flags), then InitializeApiImpl(0x6336, 0x2712).
//   - Every runtime API then asks QueryApiImpl(provider GUID, interface GUID, &object). When
//     the answer is REGDB_E_CLASSNOTREG, the title reports 0x89240107 through XErrorReport.
//
// Status:
//   - The initializers report success and log their arguments. Initialization has nothing to
//     set up here: every service is served, or refused, later in QueryApiImpl.
//   - QueryApiImpl serves the objects in providers.cpp. Each one is a COM-style object whose
//     unimplemented methods are diagnostic slots (rt/com.hpp). For a provider or interface id that
//     is not in the table, by default it logs the GUIDs and ends the process with the stub exit
//     code (86), so a boot shows which interface the title asks for next. With
//     XGR_QUERY=refuse it instead answers REGDB_E_CLASSNOTREG (or E_NOINTERFACE for a known
//     provider with another interface id) and keeps going, which maps every interface the
//     title asks for in one run. Those answers are true: nothing else is registered here.
//   - The meaning of the two 64-bit initializer arguments (they look like build numbers
//     0x6336 = 25398, 0x2712 = 10002, 0x65f4 = 26100, 0x1edd = 7901) is a hypothesis.

#include <stdint.h>

#include <rt/com.hpp>
#include <rt/diag.hpp>

#include "providers.hpp"

using rt::DWORD;
using rt::Line;

extern "C" {
__declspec(dllimport) DWORD GetEnvironmentVariableA(const char*, char*, DWORD);
void* _AddressOfReturnAddress(); // compiler intrinsic (MSVC, clang -fms-extensions)
}

namespace {

using HRESULT = int32_t;
constexpr HRESULT kOk = 0;
constexpr HRESULT kClassNotRegistered = static_cast<HRESULT>(0x80040154);
constexpr HRESULT kInvalidArg = static_cast<HRESULT>(0x80070057);

enum class QueryMode : int { kUnread = 0, kStop, kRefuse };
constinit int g_mode = 0;

QueryMode query_mode() {
    int m = __atomic_load_n(&g_mode, __ATOMIC_RELAXED);
    if (m == 0) {
        char value[16] = {};
        const DWORD n = GetEnvironmentVariableA("XGR_QUERY", value, sizeof value);
        const bool refuse = n == 6 && value[0] == 'r' && value[1] == 'e' && value[2] == 'f' &&
                            value[3] == 'u' && value[4] == 's' && value[5] == 'e';
        m = static_cast<int>(refuse ? QueryMode::kRefuse : QueryMode::kStop);
        __atomic_store_n(&g_mode, m, __ATOMIC_RELAXED);
        Line().str("xgameruntime: QueryApiImpl mode ").str(refuse ? "refuse" : "stop").emit();
    }
    return static_cast<QueryMode>(m);
}

void log_init(const char* name, void* caller, uint64_t a, uint64_t b, uint64_t flags,
              const void* options) {
    Line()
        .str("xgameruntime: ")
        .str(name)
        .kv("a", a)
        .kv("b", b)
        .kv("flags", flags)
        .kv("options", reinterpret_cast<uint64_t>(options))
        .kv("caller", reinterpret_cast<uint64_t>(caller))
        .str(" -> S_OK")
        .emit();
}

} // namespace

extern "C" {

rt::BOOL __stdcall _DllMainCRTStartup(void*, DWORD reason, void*) {
    if (reason == 1) // DLL_PROCESS_ATTACH
        xgr::setup_providers();
    return 1;
}

HRESULT InitializeApiImplEx2(uint64_t a, uint64_t b, uint64_t flags, const void* options) {
    log_init("InitializeApiImplEx2", __builtin_return_address(0), a, b, flags, options);
    return kOk;
}

HRESULT InitializeApiImplEx(uint64_t a, uint64_t b, uint64_t flags) {
    log_init("InitializeApiImplEx", __builtin_return_address(0), a, b, flags, nullptr);
    return kOk;
}

HRESULT InitializeApiImpl(uint64_t a, uint64_t b) {
    log_init("InitializeApiImpl", __builtin_return_address(0), a, b, 0, nullptr);
    return kOk;
}

// The title calls it without setting up arguments; nothing to release here.
HRESULT UninitializeApiImpl() {
    Line()
        .str("xgameruntime: UninitializeApiImpl")
        .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
        .emit();
    return kOk;
}

// The title passes an HRESULT and a message (char*, as observed at the call sites).
void XErrorReport(HRESULT hr, const char* message) {
    Line l;
    l.str("xgameruntime: XErrorReport").kv("hr", static_cast<uint32_t>(hr));
    l.kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0))).str(" message=\"");
    l.str(message != nullptr ? message : "(null)").str("\"").emit();
}

// Services this layer deliberately does not offer: QueryApiImpl answers REGDB_E_CLASSNOTREG for
// them in every mode (as for a component that is not present), and each entry records the title
// code that shows it copes with that answer. Anything not listed still stops (or is refused only
// in XGR_QUERY=refuse mode).
struct AbsentService {
    rt::Guid provider;
    const char* what;
};
constexpr AbsentService kAbsent[] = {
    // Unidentified; 44 title thunks call it (slots 3..75); the first call (exe+0x141d83064, boot
    // s16-hints, right after the A press and the save-container enumeration) is slot 3 with
    // (user handle, &context out), the shape of a per-user context such as a store context
    // (HYPOTHESIS: XStore). On a failed HRESULT that caller frees its request and marks it failed
    // (byte +0x61 = 4), the same state as when its own precondition check (exe+0x145cd7b30) fails.
    {rt::guid("0dd112ac-7c24-448c-b92b-3960fb5bd30c"), "unidentified per-user service (store-like)"},
    // Queried by one title wrapper, exe+0x1455dca58: bool f(uint32_t value) that calls slot 3 with
    // the value and returns its bool (IUnknown otherwise: released through slot 2), the shape of
    // XGameRuntimeIsFeatureAvailable(XGameRuntimeFeature) (HYPOTHESIS). On a failed query the
    // wrapper returns false (exe+0x1455dcab1): "feature not available", the answer a runtime
    // without the feature gives. Its only callers ask for 0x14 (exe+0x14563d7f7, then calls
    // exe+0x1455ea480 when available) and 0x0a (exe+0x1418e7224); in the public header's order
    // 0x14 is XGameStreaming and 0x0a XNetworking (INFERRED, not checked against the header).
    // First query: boot t13-tiling at 297 s, after the profile saves, where it stopped the title.
    {rt::guid("8836fe87-edb9-4fe3-8dad-05f0d2cd5b40"), "runtime feature query: every feature reads as unavailable"},
};

HRESULT QueryApiImpl(const void* provider, const void* iid, void** object) {
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    void* caller = __builtin_return_address(0);
    const QueryMode mode = query_mode();
    if (object != nullptr)
        *object = nullptr;
    if (object == nullptr || provider == nullptr || iid == nullptr) {
        Line().str("xgameruntime: QueryApiImpl #").dec(n).str(" -> E_INVALIDARG").emit();
        return kInvalidArg;
    }
    const xgr::Lookup found = xgr::find_provider(provider, iid);
    if (found.object != nullptr) {
        if (rt::should_log(n, 64))
            Line()
                .str("xgameruntime: QueryApiImpl #")
                .dec(n)
                .str(" ")
                .str(found.name)
                .kv("caller", reinterpret_cast<uint64_t>(caller))
                .str(" -> served")
                .emit();
        *object = found.object;
        return kOk;
    }
    for (const AbsentService& a : kAbsent) {
        if (!rt::same(provider, a.provider))
            continue;
        static constinit uint64_t absent_calls = 0;
        if (rt::should_log(rt::bump(&absent_calls), 16))
            Line().str("xgameruntime: QueryApiImpl #").dec(n).str(" provider=").guid(provider)
                .str(" iid=").guid(iid).kv("caller", reinterpret_cast<uint64_t>(caller))
                .str(" -> REGDB_E_CLASSNOTREG (service not offered: ").str(a.what).str(")").emit();
        return kClassNotRegistered;
    }
    Line l;
    l.str("xgameruntime: QueryApiImpl #").dec(n).str(" provider=").guid(provider);
    l.str(" iid=").guid(iid).kv("caller", reinterpret_cast<uint64_t>(caller));
    if (found.provider_known)
        l.str(" (provider ").str(found.name).str(", other interface id)");
    rt::stack_hint(l, _AddressOfReturnAddress(), 48);
    if (mode == QueryMode::kStop) {
        l.str(" -> not implemented, stopping").emit();
        rt::stub("xgameruntime.dll", "QueryApiImpl", caller, reinterpret_cast<uint64_t>(provider),
                 reinterpret_cast<uint64_t>(iid), reinterpret_cast<uint64_t>(object), 0);
    }
    if (found.provider_known) {
        l.str(" -> E_NOINTERFACE (refuse mode)").emit();
        return rt::com::kNoInterface;
    }
    l.str(" -> REGDB_E_CLASSNOTREG (refuse mode)").emit();
    return kClassNotRegistered;
}

} // extern "C"
