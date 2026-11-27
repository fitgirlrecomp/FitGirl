/* TLS reference test (own program, no CRT).
 *
 * Threads A and B each read the TLS variable of tlsfix.dll (expected 11), wait until both
 * have read, write 21 and 31 respectively, wait until both have written, then re-read
 * their own value. After A and B have exited, thread C reads the variable and must see
 * the initial 11. The main thread checks its own copy before and after.
 *
 * Exit code: 0 PASS, 1 a TLS value differed from the expectation, 2 an API call failed
 * or a wait timed out. One line per check is written to stdout. */

typedef void* HANDLE;
typedef unsigned long DWORD; /* 32-bit on Windows x64 (LLP64) */
typedef int BOOL;
typedef DWORD (*thread_fn)(void*);

__declspec(dllimport) HANDLE CreateThread(void*, unsigned long long, thread_fn, void*, DWORD,
                                          DWORD*);
__declspec(dllimport) DWORD WaitForSingleObject(HANDLE, DWORD);
__declspec(dllimport) HANDLE CreateEventW(void*, BOOL, BOOL, const unsigned short*);
__declspec(dllimport) BOOL SetEvent(HANDLE);
__declspec(dllimport) BOOL CloseHandle(HANDLE);
__declspec(dllimport) HANDLE GetStdHandle(DWORD);
__declspec(dllimport) BOOL WriteFile(HANDLE, const void*, DWORD, DWORD*, void*);
__declspec(dllimport) __attribute__((noreturn)) void ExitProcess(unsigned);

__declspec(dllimport) int tls_get(void);
__declspec(dllimport) void tls_set(int);

#define TIMEOUT_MS 10000
#define STD_OUTPUT_HANDLE ((DWORD)-11)

/* The compiler may emit calls to memset for aggregate initialization. */
void* memset(void* dst, int c, unsigned long long n) {
    unsigned char* p = dst;
    while (n--) *p++ = (unsigned char)c;
    return dst;
}

static char out_buf[2048];
static unsigned out_len;

static void put(const char* s) {
    while (*s && out_len < sizeof out_buf) out_buf[out_len++] = *s++;
}
static void put_int(int v) {
    char tmp[12];
    int n = 0;
    unsigned u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
    do { tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u && n < 11);
    if (v < 0) put("-");
    while (n) { char c[2] = {tmp[--n], 0}; put(c); }
}
static void flush(void) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), out_buf, out_len, &written, 0);
    out_len = 0;
}

struct worker {
    int write_value;
    HANDLE my_read, other_read, my_wrote, other_wrote;
    int initial, reread, api_error;
};

static DWORD worker_main(void* arg) {
    struct worker* w = arg;
    w->initial = tls_get();
    SetEvent(w->my_read);
    if (WaitForSingleObject(w->other_read, TIMEOUT_MS) != 0) { w->api_error = 1; return 2; }
    tls_set(w->write_value);
    SetEvent(w->my_wrote);
    if (WaitForSingleObject(w->other_wrote, TIMEOUT_MS) != 0) { w->api_error = 1; return 2; }
    w->reread = tls_get();
    return 0;
}

static DWORD late_main(void* arg) {
    *(int*)arg = tls_get();
    return 0;
}

static int check(const char* label, int observed, int expected) {
    put(label); put(" observed="); put_int(observed); put(" expected="); put_int(expected);
    put(observed == expected ? " ok\n" : " MISMATCH\n");
    return observed == expected;
}

static HANDLE event(void) { return CreateEventW(0, 1, 0, 0); } /* manual reset, unsignaled */

static int join(HANDLE t) {
    const int ok = t != 0 && WaitForSingleObject(t, TIMEOUT_MS) == 0;
    if (t) CloseHandle(t);
    return ok;
}

int start(void) {
    int pass = 1, api_ok = 1;
    pass &= check("main initial", tls_get(), 11);

    HANDLE read_a = event(), read_b = event(), wrote_a = event(), wrote_b = event();
    api_ok &= read_a && read_b && wrote_a && wrote_b;
    struct worker a = {21, read_a, read_b, wrote_a, wrote_b, -1, -1, 0};
    struct worker b = {31, read_b, read_a, wrote_b, wrote_a, -1, -1, 0};
    if (api_ok) {
        HANDLE ta = CreateThread(0, 0, worker_main, &a, 0, 0);
        HANDLE tb = CreateThread(0, 0, worker_main, &b, 0, 0);
        api_ok &= join(ta);
        api_ok &= join(tb);
    }
    api_ok &= !a.api_error && !b.api_error;
    pass &= check("A initial", a.initial, 11);
    pass &= check("B initial", b.initial, 11);
    pass &= check("A reread", a.reread, 21);
    pass &= check("B reread", b.reread, 31);

    int late = -1;
    if (api_ok) api_ok &= join(CreateThread(0, 0, late_main, &late, 0, 0));
    pass &= check("C initial", late, 11);
    pass &= check("main final", tls_get(), 11);

    CloseHandle(read_a); CloseHandle(read_b); CloseHandle(wrote_a); CloseHandle(wrote_b);
    put(!api_ok ? "result ERROR (API failure or timeout)\n" : pass ? "result PASS\n" : "result FAIL\n");
    flush();
    ExitProcess(!api_ok ? 2u : pass ? 0u : 1u);
}
