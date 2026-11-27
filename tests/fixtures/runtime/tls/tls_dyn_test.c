/* TLS of a DLL loaded with LoadLibraryW after a thread already exists.
 * Thread P starts before the load and waits; after tlsfix.dll is loaded, P must see the
 * initial 11, write 41 and read 41 back. A thread Q started after the load must see 11, and
 * the main thread must see 11 before and after.
 * Exit code: 0 PASS, 1 mismatch, 2 API failure or timeout. */
#include "common.h"

__declspec(dllimport) HANDLE LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(HANDLE, const char*);

typedef int (*get_fn)(void);
typedef void (*set_fn)(int);

static volatile get_fn tls_get;
static volatile set_fn tls_set;

struct early { HANDLE go; int initial, reread, api_error; };

static DWORD early_main(void* arg) {
    struct early* e = arg;
    if (WaitForSingleObject(e->go, TIMEOUT_MS) != 0 || !tls_get) { e->api_error = 1; return 2; }
    e->initial = tls_get();
    tls_set(41);
    e->reread = tls_get();
    return 0;
}

static DWORD late_main(void* arg) {
    *(int*)arg = tls_get();
    return 0;
}

int start(void) {
    int pass = 1, api_ok = 1;
    struct early p = {event(), -1, -1, 0};
    api_ok &= p.go != 0;
    HANDLE tp = api_ok ? CreateThread(0, 0, early_main, &p, 0, 0) : 0;
    api_ok &= tp != 0;

    static const unsigned short dll[] = {'t','l','s','f','i','x','.','d','l','l',0};
    HANDLE module = LoadLibraryW(dll);
    api_ok &= module != 0;
    if (module) {
        tls_get = (get_fn)GetProcAddress(module, "tls_get");
        tls_set = (set_fn)GetProcAddress(module, "tls_set");
        api_ok &= tls_get != 0 && tls_set != 0;
    }
    if (!api_ok) { SetEvent(p.go); join(tp); finish(0, 0); }

    pass &= check("main initial", tls_get(), 11);
    SetEvent(p.go);
    api_ok &= join(tp) && !p.api_error;
    pass &= check("pre-existing thread initial", p.initial, 11);
    pass &= check("pre-existing thread reread", p.reread, 41);

    int late = -1;
    api_ok &= join(CreateThread(0, 0, late_main, &late, 0, 0));
    pass &= check("new thread initial", late, 11);
    pass &= check("main final", tls_get(), 11);
    CloseHandle(p.go);
    finish(api_ok, pass);
}
