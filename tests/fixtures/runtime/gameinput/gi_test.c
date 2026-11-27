/* Test of our GameInput.dll under Wine (own code, no CRT). Imports GameInputCreate by
 * ordinal 1, as the title does, so the loader decides which GameInput.dll serves it.
 *   expected: exit 0, stdout = expected-gi-pass.txt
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

static int called;
static void __stdcall device_callback(u64 token, void* context, void* device, u64 timestamp,
                                      unsigned current, unsigned previous) {
    (void)token; (void)context; (void)device; (void)timestamp; (void)current; (void)previous;
    called++;
}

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
    u64 token = 0;
    register_fn reg = (register_fn)gi->vtable[9];
    pass &= ok("i3 RegisterDeviceCallback (gamepad, connected, blocking)",
               reg(gi, 0, 0x40000, 1, 2, (void*)0x1234, (void*)device_callback, &token) == 0 && token != 0);
    pass &= ok("i3 no device enumerated", called == 0);
    pass &= ok("i4 invalid enumeration kind is E_INVALIDARG",
               reg(gi, 0, 0x40000, 1, 7, 0, (void*)device_callback, &token) == (int)0x80070057);
    pass &= ok("i4 null token is E_POINTER", reg(gi, 0, 0x40000, 1, 2, 0, (void*)device_callback, 0) == (int)0x80004003);
#ifdef GI_CALL_SLOT
    put("calling an unimplemented slot\n");
    flush();
    ((timestamp_fn)gi->vtable[3])(gi);
    put("slot returned\n");
    finish(1, 0);
#endif
    finish(1, pass);
}
