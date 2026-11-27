/* TLS-callback test DLL. One TLS variable initialized to 11 and one TLS callback that counts
 * notifications by reason, records whether it ran before the entry point on process attach,
 * and checks that the notified thread's TLS already holds 11.
 * With TLS_NO_CALLBACKS the callback array is empty (negative control). */
static __declspec(thread) int value = 11;

static volatile long sequence;
static volatile long counts[4]; /* by reason: 0 PROCESS_DETACH 1 PROCESS_ATTACH 2 THREAD_ATTACH 3 THREAD_DETACH */
static volatile long callback_attach_seq = -1;
static volatile long entry_attach_seq = -1;
static volatile long attach_saw_wrong_value;

static void tls_callback(void* module, unsigned long reason, void* reserved) {
    (void)module;
    (void)reserved;
    if (reason < 4) __atomic_fetch_add(&counts[reason], 1, __ATOMIC_SEQ_CST);
    if (reason == 1 && callback_attach_seq < 0)
        callback_attach_seq = __atomic_fetch_add(&sequence, 1, __ATOMIC_SEQ_CST);
    if ((reason == 1 || reason == 2) && value != 11)
        __atomic_fetch_add(&attach_saw_wrong_value, 1, __ATOMIC_SEQ_CST);
}

#ifdef TLS_NO_CALLBACKS
static void (*const callbacks[])(void*, unsigned long, void*) = {0};
#else
static void (*const callbacks[])(void*, unsigned long, void*) = {tls_callback, 0};
#endif

typedef struct {
    unsigned long long start, end, index, callbacks;
    unsigned zero_fill, characteristics;
} tls_directory;
unsigned int _tls_index = 0;
__attribute__((section(".tls"))) char _tls_start = 0;
__attribute__((section(".tls$ZZZ"))) char _tls_end = 0;
__attribute__((section(".rdata$T"))) const tls_directory _tls_used = {
    (unsigned long long)&_tls_start, (unsigned long long)&_tls_end,
    (unsigned long long)&_tls_index, (unsigned long long)callbacks, 0, 0};

int _DllMainCRTStartup(void* module, unsigned reason, void* reserved) {
    (void)module;
    (void)reserved;
    if (reason == 1 && entry_attach_seq < 0)
        entry_attach_seq = __atomic_fetch_add(&sequence, 1, __ATOMIC_SEQ_CST);
    return 1;
}

__declspec(dllexport) int tlscb_get(void) { return value; }
__declspec(dllexport) void tlscb_set(int v) { value = v; }
__declspec(dllexport) long tlscb_count(unsigned reason) { return reason < 4 ? counts[reason] : -1; }
/* 1 if the callback ran on process attach before the entry point, 0 otherwise. */
__declspec(dllexport) long tlscb_callback_before_entry(void) {
    return callback_attach_seq >= 0 && entry_attach_seq >= 0 && callback_attach_seq < entry_attach_seq;
}
__declspec(dllexport) long tlscb_attach_saw_wrong_value(void) { return attach_saw_wrong_value; }
