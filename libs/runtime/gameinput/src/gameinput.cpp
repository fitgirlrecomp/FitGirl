// GameInput.dll: the input API that the title imports by ordinal 1 (GameInputCreate). This is
// our own implementation (MIT), PE32+ with no CRT. It replaces Wine's builtin, whose
// GameInputCreate is a stub that fails (seen at boot: "fixme:ginput:GameInputCreate ... stub!").
//
// The interface is GameInput v0 (public GDK header GameInput.h). IGameInput's slots:
//    3 GetCurrentTimestamp           4 GetCurrentReading          5 GetNextReading
//    6 GetPreviousReading            7 GetTemporalReading         8 RegisterReadingCallback
//    9 RegisterDeviceCallback       10 RegisterSystemButtonCallback
//   11 RegisterKeyboardLayoutCallback 12 StopCallback            13 UnregisterCallback
//   14 CreateDispatcher             15 CreateAggregateDevice     16 FindDeviceFromId
//   17 FindDeviceFromObject         18 FindDeviceFromPlatformHandle
//   19 FindDeviceFromPlatformString 20 EnableOemDeviceSupport    21 SetFocusPolicy
//
// Status: no input device backend yet. This layer has no devices, and the implemented
// methods say so truthfully:
//   - 9 RegisterDeviceCallback keeps the registration and returns a token. Even a blocking
//     enumeration calls the callback for no device, because none is connected.
//   - Every other slot is a diagnostic slot (rt/com.hpp): it logs and exits with 86.
// The title calls slot 9 with (no device, GameInputKindGamepad, GameInputDeviceConnected,
// GameInputBlockingEnumeration, context, callback, &token); that matches the header
// (findings: /home/raineri/GTA6/derived/FINDINGS-xgameruntime-2026-11-27.md, iteration 2).

#include <stdint.h>

#include <rt/com.hpp>
#include <rt/diag.hpp>

using rt::DWORD;
using rt::Line;
using namespace rt::com;

namespace {

constinit void* g_vt_input[kSlots] = {};
constinit Object g_input{g_vt_input, "GameInput.dll", "IGameInput", nullptr};

// GameInputKind, GameInputDeviceStatus and GameInputEnumerationKind values (GameInput.h).
constexpr uint32_t kEnumerationBlocking = 2;
constexpr uint32_t kEnumerationKinds = 3; // None, Async, Blocking

struct Registration {
    uint64_t token; // 0: free
    void* device;
    uint32_t kind;
    uint32_t status_filter;
    void* context;
    void* callback;
};
constexpr unsigned kMaxRegistrations = 64;
constinit Registration g_device_callbacks[kMaxRegistrations] = {};
constinit uint64_t g_next_token = 0;

HRESULT register_device_callback(const Object* self, void* device, uint32_t kind,
                                 uint32_t status_filter, uint32_t enumeration, void* context,
                                 void* callback, uint64_t* token) {
    static constinit uint64_t calls = 0;
    void* caller = __builtin_return_address(0);
    log_call(self, 9, "RegisterDeviceCallback", &calls, caller, reinterpret_cast<uint64_t>(device),
             kind, status_filter);
    if (callback == nullptr || token == nullptr)
        return kPointer;
    if (enumeration >= kEnumerationKinds)
        return kInvalidArg;
    for (Registration& r : g_device_callbacks) {
        uint64_t expected = 0;
        const uint64_t mine = rt::bump(&g_next_token);
        if (__atomic_compare_exchange_n(&r.token, &expected, mine, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            r.device = device;
            r.kind = kind;
            r.status_filter = status_filter;
            r.context = context;
            r.callback = callback;
            *token = mine;
            Line()
                .str("GameInput.dll: device callback registered")
                .kv("token", mine)
                .kv("kind", kind)
                .kv("status", status_filter)
                .kv("enumeration", enumeration)
                .str(enumeration == kEnumerationBlocking ? " (blocking: 0 devices to enumerate)"
                                                         : " (0 devices)")
                .emit();
            return kOk;
        }
    }
    return kOutOfMemory;
}

void setup() {
    init_vtable(g_vt_input);
    g_vt_input[9] = reinterpret_cast<void*>(&register_device_callback);
}

} // namespace

extern "C" {

rt::BOOL __stdcall _DllMainCRTStartup(void*, DWORD reason, void*) {
    if (reason == 1) // DLL_PROCESS_ATTACH
        setup();
    return 1;
}

// HRESULT GameInputCreate(IGameInput** gameInput). The object is static, so every call
// returns the same one.
HRESULT GameInputCreate(void** out) {
    Line()
        .str("GameInput.dll: GameInputCreate")
        .kv("out", reinterpret_cast<uint64_t>(out))
        .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
        .emit();
    if (out == nullptr)
        return kPointer;
    *out = &g_input;
    return kOk;
}

} // extern "C"
