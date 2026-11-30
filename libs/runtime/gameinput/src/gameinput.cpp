// GameInput.dll: the input API that the title imports by ordinal 1 (GameInputCreate). This is
// our own implementation (MIT), PE32+ with no CRT. It replaces Wine's builtin, whose
// GameInputCreate is a stub that fails (seen at boot: "fixme:ginput:GameInputCreate ... stub!").
//
// The interface is GameInput v0 (public GDK header GameInput.h). Slots:
//   IGameInput
//     3 GetCurrentTimestamp           4 GetCurrentReading          5 GetNextReading
//     6 GetPreviousReading            7 GetTemporalReading         8 RegisterReadingCallback
//     9 RegisterDeviceCallback       10 RegisterSystemButtonCallback
//    11 RegisterKeyboardLayoutCallback 12 StopCallback            13 UnregisterCallback
//    14 CreateDispatcher             15 CreateAggregateDevice     16 FindDeviceFromId
//    17 FindDeviceFromObject         18 FindDeviceFromPlatformHandle
//    19 FindDeviceFromPlatformString 20 EnableOemDeviceSupport    21 SetFocusPolicy
//   IGameInputDevice
//     3 GetDeviceInfo  4 GetDeviceStatus  5 GetBatteryState  6 CreateForceFeedbackEffect
//     7 IsForceFeedbackMotorPoweredOn  8 SetForceFeedbackMotorGain  9 SetHapticMotorState
//    10 SetRumbleState  11 SetInputSynchronizationState  12 SendInputSynchronizationHint
//    13 PowerOff  14..20 raw device access
//   IGameInputReading
//     3 GetInputKind  4 GetSequenceNumber  5 GetTimestamp  6 GetDevice  7 GetRawReport
//     8..13 controller axis / button / switch counts and states  14 GetKeyCount  15 GetKeyState
//    16 GetMouseState  17 GetTouchCount  18 GetTouchState  19 GetMotionState
//    20 GetArcadeStickState  21 GetFlightStickState  22 GetGamepadState
//    23 GetRacingWheelState  24 GetUiNavigationState
//
// Devices: one virtual gamepad (GameInputKindGamepad), connected from the start. Its state is
// read when the title asks for a reading, from the sources of pad_input.hpp: the host keyboard
// (GetAsyncKeyState, Wine's view of the X11 keyboard), XInput pads (xinput1_4.dll; Wine maps
// host pads through winebus) and the control script named by GAMEINPUT_CONTROL. Environment:
//   GAMEINPUT_PAD=0       no device at all (the behaviour before the pad; negative control)
//   GAMEINPUT_HOST=0      ignore the host keyboard and XInput (only the script drives the pad)
//   GAMEINPUT_CONTROL=<windows path>  control script, read as it grows (pad_input.hpp Script)
// No keyboard device is exposed (the title also registers for GameInputKindKeyboard; it gets
// no device): the keyboard drives the pad. Rumble is accepted and not rendered (no backend).
// Every slot without an implementation is a diagnostic slot (rt/com.hpp): it logs and exits 86.
//
// The title registers device callbacks (gamepad 0x40000 and keyboard 0x10, status filter
// Connected, blocking enumeration): findings /home/raineri/GTA6/derived/FINDINGS-xgameruntime-
// 2026-11-27.md, iteration 2; boot s15.

#include <stdint.h>

#include <rt/com.hpp>
#include <rt/diag.hpp>

#include "pad_input.hpp"

using rt::DWORD;
using rt::Line;
using namespace rt::com;

extern "C" {
__declspec(dllimport) DWORD GetEnvironmentVariableA(const char*, char*, DWORD);
__declspec(dllimport) DWORD GetEnvironmentVariableW(const wchar_t*, wchar_t*, DWORD);
__declspec(dllimport) void* LoadLibraryA(const char*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) rt::BOOL QueryPerformanceCounter(int64_t*);
__declspec(dllimport) rt::BOOL QueryPerformanceFrequency(int64_t*);
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, DWORD, void*);
__declspec(dllimport) void* CreateFileW(const wchar_t*, DWORD, DWORD, void*, DWORD, DWORD, void*);
__declspec(dllimport) rt::BOOL ReadFile(void*, void*, DWORD, DWORD*, void*);
__declspec(dllimport) void AcquireSRWLockExclusive(void**);
__declspec(dllimport) void ReleaseSRWLockExclusive(void**);
}

namespace {

constexpr HRESULT kReadingNotFound = static_cast<HRESULT>(0x838A0003); // GAMEINPUT_E_READING_NOT_FOUND

// GameInputKind, GameInputDeviceStatus and GameInputEnumerationKind values (GameInput.h).
constexpr uint32_t kKindGamepad = 0x40000;
constexpr uint32_t kStatusConnected = 0x1, kStatusInputEnabled = 0x2;
constexpr uint32_t kEnumerationKinds = 3; // None, Async, Blocking

bool env_is(const char* name, char value) {
    char v[4] = {};
    return GetEnvironmentVariableA(name, v, sizeof v) == 1 && v[0] == value;
}

uint64_t now_us() {
    static constinit int64_t freq = 0;
    if (freq == 0)
        QueryPerformanceFrequency(&freq);
    int64_t t = 0;
    QueryPerformanceCounter(&t);
    return static_cast<uint64_t>(t / freq) * 1000000u +
           static_cast<uint64_t>(t % freq) * 1000000u / static_cast<uint64_t>(freq);
}

// ---- the virtual pad -------------------------------------------------------------------------

// GameInputDeviceInfo v0: the fields up to supportedRumbleMotors, then counts and detail pointers
// left zero (no axes / buttons / switches described: the title reads gamepad state through
// GetGamepadState). deviceId at +0x20 (APP_LOCAL_DEVICE_ID, 32 bytes).
struct DeviceInfo {
    uint32_t info_size;
    uint16_t vendor_id, product_id, revision;
    uint8_t interface_number, collection_number;
    uint16_t usage_page, usage_id;
    uint16_t hardware_version[4], firmware_version[4];
    uint8_t device_id[32];
    uint8_t device_root_id[32];
    int32_t device_family;
    uint32_t capabilities;
    uint32_t supported_input;
    uint32_t supported_rumble_motors;
    uint64_t rest[26]; // report / axis / button / switch counts, info pointers: zero
};
static_assert(__builtin_offsetof(DeviceInfo, device_id) == 0x20);
static_assert(__builtin_offsetof(DeviceInfo, supported_input) == 0x68);

struct Device {
    Object obj;
    DeviceInfo info;
};

constinit void* g_vt_input[kSlots] = {};
constinit Object g_input{g_vt_input, "GameInput.dll", "IGameInput", nullptr};
constinit void* g_vt_device[kSlots] = {};
constinit Device g_pad{{g_vt_device, "GameInput.dll", "IGameInputDevice(pad)", nullptr}, {}};
constinit void* g_vt_reading[kSlots] = {};

bool g_pad_enabled = false; // set in setup()

// Pad state and its sources, under g_lock.
constinit void* g_lock = nullptr;
constinit gi::Script g_script{};
constinit gi::PadState g_state{};
constinit uint64_t g_sequence = 1;
constinit uint64_t g_state_time = 0;
constinit uint64_t g_last_poll = 0;

struct Sources {
    bool resolved;
    bool host;
    using GetAsyncKeyState = int16_t (*)(int);
    using XInputGetState = DWORD (*)(DWORD, void*);
    GetAsyncKeyState key_state;
    XInputGetState xinput_state;
    void* script; // file handle or null
    char line[256];
    unsigned line_len;
    uint64_t line_number;
    uint64_t last_read;
};
constinit Sources g_src{};

void resolve_sources() {
    if (g_src.resolved)
        return;
    g_src.resolved = true;
    g_src.host = !env_is("GAMEINPUT_HOST", '0');
    if (g_src.host) {
        if (void* u = LoadLibraryA("user32.dll"))
            g_src.key_state =
                reinterpret_cast<Sources::GetAsyncKeyState>(GetProcAddress(u, "GetAsyncKeyState"));
        if (void* x = LoadLibraryA("xinput1_4.dll"))
            g_src.xinput_state =
                reinterpret_cast<Sources::XInputGetState>(GetProcAddress(x, "XInputGetState"));
    }
    wchar_t path[260] = {};
    const DWORD n = GetEnvironmentVariableW(L"GAMEINPUT_CONTROL", path, 260);
    if (n > 0 && n < 260) {
        void* h = CreateFileW(path, 0x80000000u /*GENERIC_READ*/, 7 /*share all*/, nullptr,
                              3 /*OPEN_EXISTING*/, 0, nullptr);
        if (h != reinterpret_cast<void*>(-1))
            g_src.script = h;
    }
    Line()
        .str("GameInput.dll: pad sources: keyboard ")
        .str(g_src.key_state ? "yes" : "no")
        .str(", xinput ")
        .str(g_src.xinput_state ? "yes" : "no")
        .str(", control script ")
        .str(g_src.script ? "open" : (n > 0 ? "NOT OPENED" : "none"))
        .emit();
}

// Reads what was appended to the control script and queues its complete lines.
void read_script(uint64_t now) {
    if (g_src.script == nullptr || now - g_src.last_read < 50000)
        return;
    g_src.last_read = now;
    char buf[512];
    DWORD got = 0;
    while (ReadFile(g_src.script, buf, sizeof buf, &got, nullptr) && got > 0) {
        for (DWORD i = 0; i < got; ++i) {
            const char c = buf[i];
            if (c != '\n') {
                if (g_src.line_len < sizeof g_src.line)
                    g_src.line[g_src.line_len] = c;
                ++g_src.line_len;
                continue;
            }
            ++g_src.line_number;
            gi::Command cmd{};
            bool empty = false;
            const bool ok = g_src.line_len <= sizeof g_src.line &&
                            gi::parse_command(g_src.line, g_src.line_len, &cmd, &empty);
            if (!ok)
                Line().str("GameInput.dll: control script line ").dec(g_src.line_number)
                    .str(" malformed: ignored").emit();
            else if (!empty && !g_script.push(cmd))
                Line().str("GameInput.dll: control script queue full: line ")
                    .dec(g_src.line_number).str(" dropped").emit();
            g_src.line_len = 0;
        }
        got = 0;
    }
}

// Samples every source; a change of state starts a new reading (sequence + 1).
void poll() {
    const uint64_t now = now_us();
    resolve_sources();
    read_script(now);
    const gi::Command* started = nullptr;
    gi::PadState s{};
    s.buttons = g_script.sample(now, &started);
    if (started != nullptr)
        Line()
            .str("GameInput.dll: scripted ")
            .str(started->wait ? "wait" : "press")
            .kv("buttons", started->buttons)
            .kv("ms", started->ms)
            .emit();
    if (g_src.key_state != nullptr)
        s = gi::merge(s, gi::keyboard_to_pad(
                             [](int vk) { return (g_src.key_state(vk) & 0x8000) != 0; }));
    if (g_src.xinput_state != nullptr) {
        struct {
            DWORD packet;
            gi::XInputGamepad pad;
        } x{};
        for (DWORD user = 0; user < 4; ++user)
            if (g_src.xinput_state(user, &x) == 0)
                s = gi::merge(s, gi::xinput_to_pad(x.pad));
    }
    g_last_poll = now;
    if (!(s == g_state) || g_state_time == 0) {
        if (s.buttons != g_state.buttons)
            Line().str("GameInput.dll: pad").kv("buttons", s.buttons)
                .kv("sequence", g_sequence + 1).emit();
        g_state = s;
        ++g_sequence;
        g_state_time = now;
    }
}

// ---- readings --------------------------------------------------------------------------------

struct Reading {
    Object obj;
    uint32_t refs;
    uint64_t sequence;
    uint64_t timestamp;
    gi::PadState pad;
};

uint32_t reading_add_ref(Reading* r) {
    return __atomic_add_fetch(&r->refs, 1, __ATOMIC_RELAXED);
}
uint32_t reading_release(Reading* r) {
    const uint32_t left = __atomic_sub_fetch(&r->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0)
        HeapFree(GetProcessHeap(), 0, r);
    return left;
}
uint32_t reading_kind(const Reading*) {
    return kKindGamepad;
}
uint64_t reading_sequence(const Reading* r, uint32_t kind) {
    return (kind & kKindGamepad) ? r->sequence : 0;
}
uint64_t reading_timestamp(const Reading* r) {
    return r->timestamp;
}
void reading_device(const Reading*, void** device) {
    if (device != nullptr)
        *device = &g_pad;
}
// The controller axis / button / switch counts: the pad describes none (DeviceInfo counts 0).
uint32_t reading_zero_count(const Reading*) {
    return 0;
}
bool reading_gamepad(const Reading* r, gi::PadState* out) {
    if (out == nullptr)
        return false;
    *out = r->pad;
    return true;
}

// A new reading of the pad's current state (one reference), or null.
Reading* make_reading() {
    auto* r = static_cast<Reading*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Reading)));
    if (r == nullptr)
        return nullptr;
    r->obj = Object{g_vt_reading, "GameInput.dll", "IGameInputReading", nullptr};
    r->refs = 1;
    r->sequence = g_sequence;
    r->timestamp = g_state_time;
    r->pad = g_state;
    return r;
}

bool wants_pad(uint32_t kind, const void* device) {
    return g_pad_enabled && (kind & kKindGamepad) != 0 && (device == nullptr || device == &g_pad);
}

// ---- IGameInput ------------------------------------------------------------------------------

uint64_t get_current_timestamp(const Object*) {
    return now_us();
}

HRESULT get_current_reading(const Object* self, uint32_t kind, void* device, Reading** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 4, "GetCurrentReading", &calls, __builtin_return_address(0), kind,
             reinterpret_cast<uint64_t>(device));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (!wants_pad(kind, device))
        return kReadingNotFound;
    AcquireSRWLockExclusive(&g_lock);
    poll();
    Reading* r = make_reading();
    ReleaseSRWLockExclusive(&g_lock);
    if (r == nullptr)
        return kOutOfMemory;
    *out = r;
    return kOk;
}

// The pad keeps only its current state, so the "next" reading after `reference` is the current
// one when it is newer, and nothing otherwise.
HRESULT get_next_reading(const Object* self, const Reading* reference, uint32_t kind,
                         void* device, Reading** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 5, "GetNextReading", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(reference), kind, reinterpret_cast<uint64_t>(device));
    if (out == nullptr || reference == nullptr)
        return kPointer;
    *out = nullptr;
    if (!wants_pad(kind, device))
        return kReadingNotFound;
    AcquireSRWLockExclusive(&g_lock);
    poll();
    Reading* r = g_sequence > reference->sequence ? make_reading() : nullptr;
    const bool newer = g_sequence > reference->sequence;
    ReleaseSRWLockExclusive(&g_lock);
    if (!newer)
        return kReadingNotFound;
    if (r == nullptr)
        return kOutOfMemory;
    *out = r;
    return kOk;
}

// No history is kept: there is never a previous reading.
HRESULT get_previous_reading(const Object* self, const Reading* reference, uint32_t kind,
                             void* device, Reading** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 6, "GetPreviousReading", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(reference), kind, reinterpret_cast<uint64_t>(device));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    return kReadingNotFound;
}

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

// GameInputDeviceCallback(token, context, device, timestamp, currentStatus, previousStatus).
using DeviceCallback = void (*)(uint64_t, void*, void*, uint64_t, uint32_t, uint32_t);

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
        if (!__atomic_compare_exchange_n(&r.token, &expected, mine, false, __ATOMIC_ACQ_REL,
                                         __ATOMIC_RELAXED))
            continue;
        r.device = device;
        r.kind = kind;
        r.status_filter = status_filter;
        r.context = context;
        r.callback = callback;
        *token = mine;
        constexpr uint32_t status = kStatusConnected | kStatusInputEnabled;
        const bool pad = wants_pad(kind, device) && (status_filter & status) != 0;
        Line()
            .str("GameInput.dll: device callback registered")
            .kv("token", mine)
            .kv("kind", kind)
            .kv("status", status_filter)
            .kv("enumeration", enumeration)
            .str(pad ? " (1 device: the pad)" : " (0 devices)")
            .emit();
        // Enumeration (async or blocking) reports the devices already connected; both are done
        // here, on the caller's thread, before returning (for blocking, that is the contract).
        if (pad && enumeration != 0) {
            reinterpret_cast<DeviceCallback>(callback)(mine, context, &g_pad, now_us(), status, 0);
            Line().str("GameInput.dll: device callback returned").kv("token", mine).emit();
        }
        return kOk;
    }
    return kOutOfMemory;
}

void stop_callback(const Object* self, uint64_t token) {
    static constinit uint64_t calls = 0;
    log_call(self, 12, "StopCallback", &calls, __builtin_return_address(0), token);
}

bool unregister_callback(const Object* self, uint64_t token, uint64_t timeout_us) {
    static constinit uint64_t calls = 0;
    log_call(self, 13, "UnregisterCallback", &calls, __builtin_return_address(0), token,
             timeout_us);
    for (Registration& r : g_device_callbacks) {
        uint64_t expected = token;
        if (token != 0 && __atomic_compare_exchange_n(&r.token, &expected, 0, false,
                                                      __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return true;
    }
    return false;
}

void set_focus_policy(const Object* self, uint32_t policy) {
    static constinit uint64_t calls = 0;
    log_call(self, 21, "SetFocusPolicy (accepted; one process has the pad)", &calls,
             __builtin_return_address(0), policy);
}

// ---- IGameInputDevice ------------------------------------------------------------------------

const DeviceInfo* device_info(const Device* d) {
    return &d->info;
}
uint32_t device_status(const Device*) {
    return kStatusConnected | kStatusInputEnabled;
}
void device_set_rumble(const Device* d, const float* params) {
    static constinit uint64_t calls = 0;
    // GameInputRumbleParams: low, high, left trigger, right trigger (floats).
    log_call(&d->obj, 10, "SetRumbleState (no rumble backend: not rendered)", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(params));
}

void setup() {
    init_vtable(g_vt_input, "IGameInput");
    g_vt_input[3] = reinterpret_cast<void*>(&get_current_timestamp);
    g_vt_input[4] = reinterpret_cast<void*>(&get_current_reading);
    g_vt_input[5] = reinterpret_cast<void*>(&get_next_reading);
    g_vt_input[6] = reinterpret_cast<void*>(&get_previous_reading);
    g_vt_input[9] = reinterpret_cast<void*>(&register_device_callback);
    g_vt_input[12] = reinterpret_cast<void*>(&stop_callback);
    g_vt_input[13] = reinterpret_cast<void*>(&unregister_callback);
    g_vt_input[21] = reinterpret_cast<void*>(&set_focus_policy);

    init_vtable(g_vt_device, "IGameInputDevice");
    g_vt_device[3] = reinterpret_cast<void*>(&device_info);
    g_vt_device[4] = reinterpret_cast<void*>(&device_status);
    g_vt_device[10] = reinterpret_cast<void*>(&device_set_rumble);

    init_vtable(g_vt_reading, "IGameInputReading");
    g_vt_reading[1] = reinterpret_cast<void*>(&reading_add_ref);
    g_vt_reading[2] = reinterpret_cast<void*>(&reading_release);
    g_vt_reading[3] = reinterpret_cast<void*>(&reading_kind);
    g_vt_reading[4] = reinterpret_cast<void*>(&reading_sequence);
    g_vt_reading[5] = reinterpret_cast<void*>(&reading_timestamp);
    g_vt_reading[6] = reinterpret_cast<void*>(&reading_device);
    g_vt_reading[8] = reinterpret_cast<void*>(&reading_zero_count);  // GetControllerAxisCount
    g_vt_reading[10] = reinterpret_cast<void*>(&reading_zero_count); // GetControllerButtonCount
    g_vt_reading[12] = reinterpret_cast<void*>(&reading_zero_count); // GetControllerSwitchCount
    g_vt_reading[22] = reinterpret_cast<void*>(&reading_gamepad);

    DeviceInfo& info = g_pad.info;
    info.info_size = sizeof(DeviceInfo);
    // A fixed, layer-made id: "harness-pad" then the pad number.
    const char id[] = "harness-pad";
    for (unsigned i = 0; i + 1 < sizeof id; ++i)
        info.device_id[i] = info.device_root_id[i] = static_cast<uint8_t>(id[i]);
    info.device_id[31] = info.device_root_id[31] = 1;
    // GameInputDeviceFamily (v0): Virtual -1, Aggregate 0, XboxOne 1, Xbox360 2, Hid 3, I8042 4.
    // The pad presents the Xbox One / Series gamepad interface (the console's own pad).
    info.device_family = 1;
    info.supported_input = kKindGamepad;
    info.supported_rumble_motors = 0x3; // low / high frequency (accepted, not rendered)

    g_pad_enabled = !env_is("GAMEINPUT_PAD", '0');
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
        .str(g_pad_enabled ? " (1 virtual pad)" : " (GAMEINPUT_PAD=0: no device)")
        .emit();
    if (out == nullptr)
        return kPointer;
    *out = &g_input;
    return kOk;
}

} // extern "C"
