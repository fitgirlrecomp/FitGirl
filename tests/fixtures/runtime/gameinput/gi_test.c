/* Test of our GameInput.dll under Wine (own code, no CRT). Imports GameInputCreate by
 * ordinal 1, as the title does, so the loader decides which GameInput.dll serves it.
 *   gi_test.exe: the virtual pad, driven by a control script (host sources off);
 *                exit 0, stdout = expected-gi-pass.txt
 *   gi_nopad.exe (-DGI_NO_PAD, run with GAMEINPUT_PAD=0): negative control, no device and no
 *                reading; stdout = expected-gi-nopad.txt
 *   gi_slot.exe (-DGI_CALL_SLOT): an unimplemented IGameInput slot exits with 86
 */
#include "../tls/common.h"

typedef unsigned long long u64;
__declspec(dllimport) int GameInputCreate(void**);
__declspec(dllimport) void* GetModuleHandleW(const unsigned short*);
__declspec(dllimport) DWORD GetModuleFileNameW(void*, unsigned short*, DWORD);

typedef struct object { void** vtable; } object;
typedef int (*register_fn)(object*, void*, unsigned, unsigned, unsigned, void*, void*, u64*);
typedef u64 (*timestamp_fn)(object*);
typedef int (*reading_fn)(object*, unsigned, void*, object**);
typedef int (*next_fn)(object*, object*, unsigned, void*, object**);
typedef const unsigned char* (*info_fn)(object*);
typedef unsigned (*u32_fn)(object*);
typedef u64 (*seq_fn)(object*, unsigned);
typedef void (*device_fn)(object*, object**);
typedef int (*pad_fn)(object*, unsigned*);
__declspec(dllimport) BOOL SetEnvironmentVariableA(const char*, const char*);
__declspec(dllimport) HANDLE CreateFileW(const unsigned short*, DWORD, DWORD, void*, DWORD, DWORD, HANDLE);

static int called;
static object* enumerated;
static unsigned enumerated_status, enumerated_previous;
static void __stdcall device_callback(u64 token, void* context, void* device, u64 timestamp,
                                      unsigned current, unsigned previous) {
    (void)token; (void)context; (void)timestamp;
    enumerated = (object*)device;
    enumerated_status = current;
    enumerated_previous = previous;
    called++;
}

/* A reading's gamepad buttons (GameInputGamepadState: buttons, then six floats). */
static unsigned buttons_of(object* r) {
    unsigned state[7] = {0xffffffff};
    if (!((pad_fn)r->vtable[22])(r, state)) return 0xffffffff;
    return state[0];
}
static unsigned release(object* r) { return ((u32_fn)r->vtable[2])(r); }

static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }

/* True when the module named GameInput.dll lives in this program's directory, not System32. */
static int ours(void) {
    static const unsigned short name[] = {'G', 'a', 'm', 'e', 'I', 'n', 'p', 'u', 't', '.', 'd', 'l', 'l', 0};
    unsigned short path[520];
    void* m = GetModuleHandleW(name);
    DWORD n = m ? GetModuleFileNameW(m, path, 520) : 0;
    /* System32 contains "system32"; our copy sits beside the test program. */
    for (DWORD i = 0; i + 8 <= n; i++) {
        const char* s = "system32";
        int k = 0;
        while (k < 8 && (path[i + k] | 0x20) == s[k]) k++;
        if (k == 8) return 0;
    }
    return n != 0;
}

void start(void) {
    int pass = ok("i1 GameInput.dll loaded from the program directory", ours());
    object* gi = 0;
    pass &= ok("i2 GameInputCreate succeeds", GameInputCreate((void**)&gi) == 0 && gi != 0);
    if (!gi) finish(1, 0);
#ifndef GI_NO_PAD
    {
        /* Control script: press A for 0 ms (still two readings), read on the first poll. */
        static const unsigned short script[] = {'g', 'i', '-', 's', 'c', 'r', 'i', 'p', 't', '.', 't', 'x', 't', 0};
        HANDLE f = CreateFileW(script, 0x40000000, 7, 0, 2 /*CREATE_ALWAYS*/, 0, 0);
        DWORD written = 0;
        WriteFile(f, "# test\nA 0\n", 11, &written, 0);
        CloseHandle(f);
        SetEnvironmentVariableA("GAMEINPUT_HOST", "0");
        SetEnvironmentVariableA("GAMEINPUT_CONTROL", "gi-script.txt");
    }
#endif
    u64 token = 0;
    register_fn reg = (register_fn)gi->vtable[9];
    pass &= ok("i3 RegisterDeviceCallback (gamepad, connected, blocking)",
               reg(gi, 0, 0x40000, 1, 2, (void*)0x1234, (void*)device_callback, &token) == 0 && token != 0);
    object* r = 0;
#ifdef GI_NO_PAD
    pass &= ok("i3 no device enumerated (GAMEINPUT_PAD=0)", called == 0);
    pass &= ok("i6 no gamepad reading (GAMEINPUT_PAD=0)",
               ((reading_fn)gi->vtable[4])(gi, 0x40000, 0, &r) == (int)0x838A0003 && r == 0);
#else
    pass &= ok("i3 the pad is enumerated once, connected and input-enabled",
               called == 1 && enumerated != 0 && enumerated_status == 3 && enumerated_previous == 0);
    if (!enumerated) finish(1, 0);
    {
        const unsigned char* info = ((info_fn)enumerated->vtable[3])(enumerated);
        const char* id = "harness-pad";
        int same = 1;
        for (int i = 0; id[i]; i++) same &= info[0x20 + i] == (unsigned char)id[i];
        pass &= ok("i5 GetDeviceInfo: gamepad input, layer-made device id",
                   *(const unsigned*)(info + 0x68) == 0x40000 && same);
        pass &= ok("i5 GetDeviceStatus is connected | input enabled",
                   ((u32_fn)enumerated->vtable[4])(enumerated) == 3);
    }
    reading_fn current = (reading_fn)gi->vtable[4];
    pass &= ok("i6 GetCurrentReading(gamepad) succeeds", current(gi, 0x40000, 0, &r) == 0 && r != 0);
    if (!r) finish(1, 0);
    object* dev = 0;
    ((device_fn)r->vtable[6])(r, &dev);
    pass &= ok("i6 the reading is a gamepad reading of the pad",
               ((u32_fn)r->vtable[3])(r) == 0x40000 && dev == enumerated);
    pass &= ok("i6 scripted A is held in the first reading", buttons_of(r) == 0x4);
    u64 seq1 = ((seq_fn)r->vtable[4])(r, 0x40000);
    pass &= ok("i6 Release frees the reading", release(r) == 0);
    pass &= ok("i7 A is still held in the second reading",
               current(gi, 0x40000, enumerated, &r) == 0 && buttons_of(r) == 0x4);
    release(r);
    pass &= ok("i7 then released", current(gi, 0x40000, 0, &r) == 0 && buttons_of(r) == 0);
    pass &= ok("i7 the release is a newer reading", ((seq_fn)r->vtable[4])(r, 0x40000) > seq1);
    object* next = 0;
    pass &= ok("i8 GetNextReading finds nothing newer while the state is unchanged",
               ((next_fn)gi->vtable[5])(gi, r, 0x40000, 0, &next) == (int)0x838A0003 && next == 0);
    release(r);
    pass &= ok("i9 no keyboard reading (no keyboard device)",
               current(gi, 0x10, 0, &r) == (int)0x838A0003);
#endif
    pass &= ok("i4 invalid enumeration kind is E_INVALIDARG",
               reg(gi, 0, 0x40000, 1, 7, 0, (void*)device_callback, &token) == (int)0x80070057);
    pass &= ok("i4 null token is E_POINTER", reg(gi, 0, 0x40000, 1, 2, 0, (void*)device_callback, 0) == (int)0x80004003);
#ifdef GI_CALL_SLOT
    put("calling an unimplemented slot\n");
    flush();
    ((timestamp_fn)gi->vtable[7])(gi);
    put("slot returned\n");
    finish(1, 0);
#endif
    finish(1, pass);
}
