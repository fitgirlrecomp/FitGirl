/* Freestanding PE32+ executable: no CRT, so the pieces a CRT would provide are defined here. */
int _fltused = 0;

__declspec(dllimport) int add(int, int);        /* fixlib.dll, by name */
__declspec(dllimport) double scale(double);     /* fixlib.dll, by name */
__declspec(dllimport) int by_ordinal(void);     /* fixlib.dll, NONAME -> by ordinal */
__declspec(dllimport) int aux_value(void);      /* fixaux.dll, delay-loaded (/delayload) */

/* Delay-load helper the linker references; never called by the inspection tests. */
void* __delayLoadHelper2(const void* descriptor, void** iat_slot) {
    (void)descriptor;
    (void)iat_slot;
    return 0;
}

/* TLS directory: lld-link points the TLS data directory at _tls_used. */
typedef struct {
    unsigned long long start, end, index, callbacks;
    unsigned zero_fill, characteristics;
} tls_directory;
unsigned int _tls_index = 0;
__attribute__((section(".tls"))) char _tls_start = 0;
__attribute__((section(".tls$ZZZ"))) char _tls_end = 0;
__declspec(thread) int tls_counter = 11;
static void tls_callback(void* module, unsigned long reason, void* reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
}
static void (*const tls_callbacks[])(void*, unsigned long, void*) = {tls_callback, 0};
__attribute__((section(".rdata$T"))) const tls_directory _tls_used = {
    (unsigned long long)&_tls_start, (unsigned long long)&_tls_end,
    (unsigned long long)&_tls_index, (unsigned long long)tls_callbacks, 64, 0};

__declspec(dllexport) int fixture_export = 5;

int counter = 7;
int* volatile counter_ptr = &counter;   /* absolute pointer -> DIR64 relocation */
char big_zero[8192];                    /* .bss merged into .data -> zero-filled tail */
char* volatile big_zero_ptr = big_zero;

int start(void) {
    big_zero_ptr[100] = 1;
    return add(*counter_ptr, 2) + (int)scale(1.0) + by_ordinal() + aux_value() + tls_counter +
           big_zero_ptr[100];
}
