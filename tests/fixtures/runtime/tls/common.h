/* Shared helpers for the TLS test programs (own code, no CRT). */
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

#define TIMEOUT_MS 10000

void* memset(void* dst, int c, unsigned long long n) {
    unsigned char* p = (unsigned char*)dst;
    while (n--) *p++ = (unsigned char)c;
    return dst;
}

static char out_buf[4096];
static unsigned out_len;

static void flush(void);
/* Buffered stdout; a full buffer is written out, never dropped (it used to truncate silently
   at 4096 bytes). */
static void put(const char* s) {
    while (*s) {
        if (out_len == sizeof out_buf)
            flush();
        out_buf[out_len++] = *s++;
    }
}
static void put_int(long v) {
    char tmp[24];
    int n = 0;
    unsigned long u = v < 0 ? 0ul - (unsigned long)v : (unsigned long)v;
    do { tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u && n < 23);
    if (v < 0) put("-");
    while (n) { char c[2] = {tmp[--n], 0}; put(c); }
}
static void flush(void) {
    DWORD written = 0;
    WriteFile(GetStdHandle((DWORD)-11), out_buf, out_len, &written, 0);
    out_len = 0;
}
static int check(const char* label, long observed, long expected) {
    put(label); put(" observed="); put_int(observed); put(" expected="); put_int(expected);
    put(observed == expected ? " ok\n" : " MISMATCH\n");
    return observed == expected;
}
static HANDLE event(void) { return CreateEventW(0, 1, 0, 0); } /* manual reset */
static int join(HANDLE t) {
    const int ok = t != 0 && WaitForSingleObject(t, TIMEOUT_MS) == 0;
    if (t) CloseHandle(t);
    return ok;
}
__attribute__((noreturn)) static void finish(int api_ok, int pass) {
    put(!api_ok ? "result ERROR (API failure or timeout)\n" : pass ? "result PASS\n" : "result FAIL\n");
    flush();
    ExitProcess(!api_ok ? 2u : pass ? 0u : 1u);
}
