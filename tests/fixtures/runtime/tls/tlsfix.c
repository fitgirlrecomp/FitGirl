/* TLS test DLL: one implicit TLS variable initialized to 11.
 * With TLS_CONTROL_SHARED the variable is an ordinary global (negative control): every
 * thread then sees the same storage and tls_test.exe must report FAIL. */
#ifdef TLS_CONTROL_SHARED
static int value = 11;
/* The control deliberately shares one value across concurrent writers. */
__declspec(dllexport) int tls_get(void) { return __atomic_load_n(&value, __ATOMIC_RELAXED); }
__declspec(dllexport) void tls_set(int v) { __atomic_store_n(&value, v, __ATOMIC_RELAXED); }
#else
static __declspec(thread) int value = 11;
__declspec(dllexport) int tls_get(void) { return value; }
__declspec(dllexport) void tls_set(int v) { value = v; }
#endif

/* No CRT: the TLS directory a CRT would provide. lld-link points the TLS data directory
 * at _tls_used; the loader copies [_tls_start, _tls_end) into each thread's block. */
typedef struct {
    unsigned long long start, end, index, callbacks;
    unsigned zero_fill, characteristics;
} tls_directory;
unsigned int _tls_index = 0;
__attribute__((section(".tls"))) char _tls_start = 0;
__attribute__((section(".tls$ZZZ"))) char _tls_end = 0;
__attribute__((section(".rdata$T"))) const tls_directory _tls_used = {
    (unsigned long long)&_tls_start, (unsigned long long)&_tls_end,
    (unsigned long long)&_tls_index, 0, 0, 0};

int _DllMainCRTStartup(void* module, unsigned reason, void* reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
    return 1;
}
