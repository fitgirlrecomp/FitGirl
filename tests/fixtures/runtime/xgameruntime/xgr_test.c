/* Test of our xgameruntime.dll under Wine (own code, no CRT). It follows the title's own
 * sequence: LoadLibrary, resolve the six exports, initialize, then query an interface.
 *   XGR_QUERY=refuse: QueryApiImpl answers REGDB_E_CLASSNOTREG and clears the out pointer:
 *                     exit 0, stdout = expected-xgr-refuse.txt
 *   XGR_QUERY unset:  QueryApiImpl logs the GUIDs and ends the process with 86
 */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) unsigned GetCurrentThreadId(void);
__declspec(dllimport) void Sleep(unsigned);
__declspec(dllimport) int CreateDirectoryW(const unsigned short*, void*);
__declspec(dllimport) void* CreateFileW(const unsigned short*, unsigned, unsigned, void*, unsigned, unsigned, void*);
typedef struct { const char* name; const char* display; unsigned blobs; unsigned long long size; long long modified; unsigned char needs_sync; } container_info;
static int g_containers;
static container_info g_container;
static unsigned char on_container(const container_info* info, void* ctx) { (void)ctx; ++g_containers; g_container = *info; return 1; }
typedef struct { const char* name; unsigned size; } gs_blob_info;
typedef struct { const char* name; unsigned size; unsigned char* data; } gs_blob;
static int g_blobs;
static unsigned g_blob_size;
static char g_blob_name[300];
static unsigned char on_blob(const gs_blob_info* info, void* ctx) {
    (void)ctx; ++g_blobs; g_blob_size = info->size;
    unsigned i = 0;
    for (; info->name[i] != 0 && i + 1 < sizeof g_blob_name; i++) g_blob_name[i] = info->name[i];
    g_blob_name[i] = 0;
    return 1;
}

typedef unsigned long long u64;
typedef int (*init2_fn)(u64, u64, u64, const void*);
typedef int (*init1_fn)(u64, u64, u64);
typedef int (*init0_fn)(u64, u64);
typedef int (*query_fn)(const void*, const void*, void**);
typedef int (*uninit_fn)(void);
typedef void (*report_fn)(int, const char*);

static const unsigned char provider[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                           0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00};
static const unsigned char iid[16] = {1, 0, 0, 0, 2, 0, 3, 0, 4, 5, 6, 7, 8, 9, 10, 11};

/* The task-queue provider as the title asks for it (provider id == interface id). */
static const unsigned char task_queue[16] = {0xcb, 0x7d, 0x3b, 0x07, 0xcf, 0x1f, 0x30, 0x40,
                                             0x94, 0xbe, 0xe3, 0xc9, 0xeb, 0x62, 0x34, 0x28};
static const unsigned char iunknown[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};

typedef struct object { void** vtable; } object;
typedef int (*qi_fn)(object*, const void*, void**);
typedef void (*check_fn)(object*);
typedef int (*create_fn)(object*, unsigned, unsigned, void**);
typedef int (*slot13_fn)(object*, void*, void*, void*);
typedef unsigned char (*process_queue_fn)(object*, void**);
typedef int (*duplicate_fn)(object*, void*, void**);
typedef int (*get_port_fn)(object*, void*, unsigned, void**);
typedef int (*composite_fn)(object*, void*, void*, void**);
typedef void (*close_fn)(object*, void*);

static const unsigned char title_provider[16] = {0x4e, 0x34, 0x3a, 0x97, 0xbf, 0x24, 0x0f, 0x4d,
                                                 0x84, 0x57, 0x56, 0xc5, 0x34, 0x89, 0x2b, 0x29};
static const unsigned char title_iid[16] = {0x42, 0xf1, 0x49, 0x25, 0x19, 0x64, 0x06, 0x4a,
                                            0x97, 0xb5, 0x93, 0x1a, 0xab, 0x7c, 0x2f, 0x34};
static const unsigned char package_provider[16] = {0x16, 0x60, 0x40, 0xaf, 0x50, 0xe8, 0xa8, 0x4a,
                                                   0xa8, 0x8d, 0x2f, 0x3d, 0xcb, 0x9d, 0xac, 0x7e};
static const unsigned char package_iid[16] = {0x6e, 0x55, 0x9d, 0x0b, 0x70, 0xab, 0xf4, 0x43,
                                              0xba, 0xa0, 0x99, 0x99, 0xac, 0x4c, 0xb0, 0x40};
static const unsigned char storage_provider[16] = {0xd4, 0xf4, 0xfa, 0xf4, 0x04, 0x2d, 0xce, 0x4f,
                                                   0xb3, 0xe0, 0x47, 0x4a, 0x71, 0x3a, 0x3e, 0x84};
static const unsigned char storage_iid[16] = {0x0c, 0xe1, 0xa4, 0x41, 0x7e, 0x5a, 0xd9, 0x41,
                                              0x8c, 0x37, 0x37, 0xbd, 0xe6, 0x2a, 0x07, 0xd6};
typedef int (*u32out_fn)(object*, unsigned*);
typedef int (*strbuf_fn)(object*, unsigned long long, char*);
typedef int (*strbuf_used_fn)(object*, unsigned long long, char*, unsigned long long*);
typedef unsigned char (*bool_fn)(object*);
typedef int (*monitor_fn)(object*, const char*, unsigned, void*, unsigned, void*, void**);
typedef struct { unsigned long long total, installed, launch; unsigned char launched, completed; } progress_t;
typedef int (*register_fn)(object*, void*, void*, void (*)(void*, void*), u64*);
typedef unsigned char (*unregister_fn)(object*, void*, u64, unsigned char);
typedef void (*close_monitor_fn)(object*, void*);
/* Accessibility provider {3e241977-6237-41e9-8559-102c2d9983f1}, iid {d722b373-8c4d-4692-9e51-d6ad9b37aa7d}. */
static const unsigned char access_provider[16] = {0x77, 0x19, 0x24, 0x3e, 0x37, 0x62, 0xe9, 0x41,
                                                  0x85, 0x59, 0x10, 0x2c, 0x2d, 0x99, 0x83, 0xf1};
static const unsigned char access_iid[16] = {0x73, 0xb3, 0x22, 0xd7, 0x4d, 0x8c, 0x92, 0x46,
                                             0x9e, 0x51, 0xd6, 0xad, 0x9b, 0x37, 0xaa, 0x7d};
typedef int (*voices_fn)(object*, void*, void (*)(void*, const void*));
typedef int (*synth_fn)(object*, void**);
static int voices_seen = 0;
static void voice_seen(void* context, const void* voice) { (void)context; (void)voice; ++voices_seen; }
static void changed(void* context, void* monitor) { (void)context; (void)monitor; }
typedef void (*progress_fn)(object*, void*, progress_t*);
static int streq(const char* a, const char* b) { while (*a && *a == *b) a++, b++; return *a == *b; }

static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }

/* XAsync (public XAsync.h / XAsyncProvider.h). */
typedef struct async_block { void* queue; void* context; void (*callback)(struct async_block*); void* internal[4]; } async_block;
typedef struct { async_block* async; unsigned long long size; void* buffer; void* context; } provider_data;
typedef int (*provider_fn)(unsigned op, const provider_data* d);
typedef int (*get_status_fn)(object*, async_block*, unsigned char);
typedef int (*get_result_size_fn)(object*, async_block*, unsigned long long*);
typedef void (*cancel_fn)(object*, async_block*);
typedef int (*run_fn)(object*, async_block*, int (*)(async_block*));
typedef int (*begin_fn)(object*, async_block*, void*, const void*, const char*, provider_fn);
typedef int (*schedule_fn)(object*, async_block*, unsigned);
typedef void (*complete_fn)(object*, async_block*, int, unsigned long long);
typedef int (*get_result_fn)(object*, async_block*, const void*, unsigned long long, void*, unsigned long long*);
typedef unsigned char (*dispatch_fn)(object*, void*, unsigned, unsigned);
typedef int (*submit_fn)(object*, void*, unsigned, void*, void (*)(void*, unsigned char));
#define E_PENDING ((int)0x8000000A)
static object* g_tq;
static volatile int g_callbacks, g_work_runs, g_cleanups, g_dowork_calls;
static volatile unsigned g_work_thread;
static void on_complete(async_block* b) { (void)b; ++g_callbacks; }
static int work_ok(async_block* b) { (void)b; ++g_work_runs; g_work_thread = GetCurrentThreadId(); return 0; }
static int g_identity;
/* Pends on its first DoWork, then completes with a 4-byte result 0xC0FFEE. */
static int test_provider(unsigned op, const provider_data* d) {
    if (op == 0) return ((schedule_fn)g_tq->vtable[9])(g_tq, d->async, 0);
    if (op == 1) {
        if (++g_dowork_calls == 1) { ((schedule_fn)g_tq->vtable[9])(g_tq, d->async, 0); return E_PENDING; }
        ((complete_fn)g_tq->vtable[10])(g_tq, d->async, 0, 4);
        return E_PENDING;
    }
    if (op == 2) { *(unsigned*)d->buffer = 0xC0FFEE; return 0; }
    if (op == 4) ++g_cleanups;
    return 0;
}
static int failing_begin(unsigned op, const provider_data* d) { (void)d; if (op == 4) ++g_cleanups; return op == 0 ? (int)0x80004005 : 0; }
static int pending_forever(unsigned op, const provider_data* d) { (void)d; if (op == 4) ++g_cleanups; return op == 1 ? E_PENDING : 0; }
static volatile int g_order[80], g_order_n;
static void serial_cb(void* ctx, unsigned char canceled) { (void)canceled; int n = g_order_n; Sleep(0); g_order[n] = (int)(long long)ctx; g_order_n = n + 1; }

void start(void) {
    static const unsigned short name[] = {'x', 'g', 'a', 'm', 'e', 'r', 'u', 'n', 't', 'i',
                                          'm', 'e', '.', 'd', 'l', 'l', 0};
    void* dll = LoadLibraryW(name);
    int pass = ok("g1 xgameruntime.dll loaded", dll != 0);
    if (!dll) finish(1, 0);
    init2_fn ex2 = (init2_fn)GetProcAddress(dll, "InitializeApiImplEx2");
    init1_fn ex = (init1_fn)GetProcAddress(dll, "InitializeApiImplEx");
    init0_fn basic = (init0_fn)GetProcAddress(dll, "InitializeApiImpl");
    query_fn query = (query_fn)GetProcAddress(dll, "QueryApiImpl");
    uninit_fn uninit = (uninit_fn)GetProcAddress(dll, "UninitializeApiImpl");
    report_fn report = (report_fn)GetProcAddress(dll, "XErrorReport");
    pass &= ok("g2 all six exports resolve", ex2 && ex && basic && query && uninit && report);
    if (!pass) finish(1, 0);
    /* The title's arguments (XGameRuntimeInitialize, flags 0 | 2). */
    pass &= ok("g3 InitializeApiImplEx2 succeeds", ex2(0x633600002712ull, 0x65f400001eddull, 2, 0) == 0);
    pass &= ok("g3 InitializeApiImplEx succeeds", ex(0x633600002712ull, 0x65f400001eddull, 2) == 0);
    pass &= ok("g3 InitializeApiImpl succeeds", basic(0x6336, 0x2712) == 0);
    report((int)0x89240107, "fixture message");
    object* tq = 0;
    pass &= ok("t1 task-queue provider served", query(task_queue, task_queue, (void**)&tq) == 0 && tq != 0);
    if (!tq) finish(1, 0);
    void* same = 0;
    pass &= ok("t2 QueryInterface(IUnknown) returns the object", ((qi_fn)tq->vtable[0])(tq, iunknown, &same) == 0 && same == tq);
    pass &= ok("t2 QueryInterface(other) is E_NOINTERFACE", ((qi_fn)tq->vtable[0])(tq, iid, &same) == (int)0x80004002 && same == 0);
    ((check_fn)tq->vtable[29])(tq);
    void* q = 0;
    pass &= ok("t3 XTaskQueueCreate(ThreadPool, Manual)", ((create_fn)tq->vtable[12])(tq, 1, 0, &q) == 0 && q != 0);
    void* bad = (void*)1;
    pass &= ok("t3 invalid dispatch mode is E_INVALIDARG", ((create_fn)tq->vtable[12])(tq, 4, 0, &bad) == (int)0x80070057 && bad == 0);
    pass &= ok("t3 null out pointer is E_POINTER", ((create_fn)tq->vtable[12])(tq, 0, 0, 0) == (int)0x80004003);
    void* pq = 0;
    pass &= ok("t4 process task queue exists", ((process_queue_fn)tq->vtable[25])(tq, &pq) && pq != 0);
    void* dup = 0;
    pass &= ok("t5 XTaskQueueDuplicateHandle gives the same queue", ((duplicate_fn)tq->vtable[15])(tq, q, &dup) == 0 && dup == q);
    pass &= ok("t5 duplicating a non-queue is E_INVALIDARG", ((duplicate_fn)tq->vtable[15])(tq, &pass, &dup) == (int)0x80070057 && dup == 0);
    void *work = 0, *completion = 0;
    pass &= ok("t6 XTaskQueueGetPort work and completion are distinct",
               ((get_port_fn)tq->vtable[14])(tq, q, 0, &work) == 0 && ((get_port_fn)tq->vtable[14])(tq, q, 1, &completion) == 0 &&
               work && completion && work != completion);
    pass &= ok("t6 port 2 is E_INVALIDARG", ((get_port_fn)tq->vtable[14])(tq, q, 2, &work) == (int)0x80070057 && work == 0);
    ((get_port_fn)tq->vtable[14])(tq, q, 0, &work);
    void* comp = 0;
    pass &= ok("t7 composite over one work port (the title's call)", ((composite_fn)tq->vtable[13])(tq, work, work, &comp) == 0 && comp && comp != q);
    pass &= ok("t7 composite over a non-port is E_INVALIDARG", ((composite_fn)tq->vtable[13])(tq, &pass, work, &dup) == (int)0x80070057);
    ((close_fn)tq->vtable[17])(tq, q);  /* the duplicate */
    ((close_fn)tq->vtable[17])(tq, q);  /* the creation reference: the composite still holds it */
    pass &= ok("t8 a queue a composite holds survives its handles' close", ((get_port_fn)tq->vtable[14])(tq, q, 1, &completion) == 0);
    ((close_fn)tq->vtable[17])(tq, comp);
    g_tq = tq;
    {
        void* mq = 0;
        ((create_fn)tq->vtable[12])(tq, 0, 0, &mq); /* Manual, Manual */
        async_block b = {mq, 0, on_complete, {0}};
        pass &= ok("x1 XAsyncRun on a manual queue: pending until dispatched",
                   ((run_fn)tq->vtable[6])(tq, &b, work_ok) == 0 && ((get_status_fn)tq->vtable[3])(tq, &b, 0) == E_PENDING && g_work_runs == 0);
        pass &= ok("x1 dispatching the completion port first runs nothing", !((dispatch_fn)tq->vtable[16])(tq, mq, 1, 0));
        pass &= ok("x1 work dispatched: done, callback queued not run",
                   ((dispatch_fn)tq->vtable[16])(tq, mq, 0, 0) && g_work_runs == 1 && ((get_status_fn)tq->vtable[3])(tq, &b, 0) == 0 && g_callbacks == 0);
        pass &= ok("x1 completion dispatched: callback runs once",
                   ((dispatch_fn)tq->vtable[16])(tq, mq, 1, 0) && g_callbacks == 1 && !((dispatch_fn)tq->vtable[16])(tq, mq, 1, 0));
        async_block p = {mq, 0, on_complete, {0}};
        unsigned value = 0; unsigned long long size = 0, used = 0;
        pass &= ok("x2 provider pends on its first DoWork", ((begin_fn)tq->vtable[7])(tq, &p, 0, &g_identity, "fixture", test_provider) == 0 &&
                   ((dispatch_fn)tq->vtable[16])(tq, mq, 0, 0) && ((get_status_fn)tq->vtable[3])(tq, &p, 0) == E_PENDING);
        pass &= ok("x2 second DoWork completes with a 4-byte result", ((dispatch_fn)tq->vtable[16])(tq, mq, 0, 0) &&
                   ((get_status_fn)tq->vtable[3])(tq, &p, 0) == 0 && ((get_result_size_fn)tq->vtable[4])(tq, &p, &size) == 0 && size == 4 && g_cleanups == 0);
        pass &= ok("x2 small buffer: E_NOT_SUFFICIENT_BUFFER", ((get_result_fn)tq->vtable[11])(tq, &p, &g_identity, 2, &value, &used) == (int)0x8007007A);
        pass &= ok("x2 wrong identity: E_INVALIDARG", ((get_result_fn)tq->vtable[11])(tq, &p, &pass, 4, &value, &used) == (int)0x80070057);
        pass &= ok("x2 result read, then cleaned up once", ((get_result_fn)tq->vtable[11])(tq, &p, &g_identity, 4, &value, &used) == 0 &&
                   value == 0xC0FFEE && used == 4 && g_cleanups == 1);
        ((dispatch_fn)tq->vtable[16])(tq, mq, 1, 0);
        pass &= ok("x2 status still readable after cleanup", ((get_status_fn)tq->vtable[3])(tq, &p, 0) == 0 && g_callbacks == 2);
        async_block f = {mq, 0, on_complete, {0}};
        pass &= ok("x3 failed Begin: returned, cleaned up, no callback queued",
                   ((begin_fn)tq->vtable[7])(tq, &f, 0, &g_identity, "fail", failing_begin) == (int)0x80004005 && g_cleanups == 2 &&
                   !((dispatch_fn)tq->vtable[16])(tq, mq, 1, 0));
        async_block c = {mq, 0, on_complete, {0}};
        ((begin_fn)tq->vtable[7])(tq, &c, 0, &g_identity, "pending", pending_forever);
        ((cancel_fn)tq->vtable[5])(tq, &c);
        pass &= ok("x4 cancel: E_ABORT, cleaned up, callback still delivered", ((get_status_fn)tq->vtable[3])(tq, &c, 0) == (int)0x80004004 &&
                   g_cleanups == 3 && ((dispatch_fn)tq->vtable[16])(tq, mq, 1, 0) && g_callbacks == 3);
        ((close_fn)tq->vtable[17])(tq, mq);
        void* pool = 0;
        ((create_fn)tq->vtable[12])(tq, 1, 1, &pool); /* ThreadPool */
        async_block w = {pool, 0, 0, {0}};
        g_work_thread = 0;
        pass &= ok("x5 thread pool: XAsyncGetStatus(wait) returns after the work ran on another thread",
                   ((run_fn)tq->vtable[6])(tq, &w, work_ok) == 0 && ((get_status_fn)tq->vtable[3])(tq, &w, 1) == 0 &&
                   g_work_thread != 0 && g_work_thread != GetCurrentThreadId());
        pass &= ok("x5 dispatch on a thread-pool port is refused", !((dispatch_fn)tq->vtable[16])(tq, pool, 0, 0));
        ((close_fn)tq->vtable[17])(tq, pool);
        void* serial = 0;
        ((create_fn)tq->vtable[12])(tq, 2, 2, &serial); /* SerializedThreadPool */
        for (long long i = 0; i < 64; ++i) ((submit_fn)tq->vtable[18])(tq, serial, 0, (void*)i, serial_cb);
        for (int i = 0; i < 400 && g_order_n < 64; ++i) Sleep(5);
        int in_order = g_order_n == 64;
        for (int i = 0; in_order && i < 64; ++i) in_order &= g_order[i] == i;
        pass &= ok("x6 serialized port: 64 callbacks one at a time, in order", in_order);
        ((close_fn)tq->vtable[17])(tq, serial);
        void* imm = 0;
        ((create_fn)tq->vtable[12])(tq, 3, 3, &imm); /* Immediate */
        const int before = g_order_n;
        pass &= ok("x7 immediate port: the callback runs inside submit", ((submit_fn)tq->vtable[18])(tq, imm, 0, (void*)99, serial_cb) == 0 &&
                   g_order_n == before + 1);
        ((close_fn)tq->vtable[17])(tq, imm);
        static const unsigned char user_provider[16] = {0x77, 0xd1, 0xac, 0x01, 0xf9, 0x91, 0x63, 0x47,
                                                        0xa3, 0x8e, 0xcc, 0xbb, 0x55, 0xce, 0x32, 0xe0};
        object* user = 0;
        void* uq = 0;
        ((create_fn)tq->vtable[12])(tq, 0, 0, &uq);
        async_block ub = {uq, 0, on_complete, {0}};
        void* handle = 0;
        typedef int (*user_add_fn)(object*, unsigned, async_block*);
        typedef int (*user_result_fn)(object*, async_block*, void**);
        pass &= ok("u1 user provider served", query(user_provider, user_provider, (void**)&user) == 0 && user != 0);
        if (user) {
            pass &= ok("u1 XUserAddAsync(AddDefaultUserSilently) completes at once", ((user_add_fn)user->vtable[7])(user, 1, &ub) == 0 &&
                       ((get_status_fn)tq->vtable[3])(tq, &ub, 0) == 0);
            pass &= ok("u1 XUserAddResult gives the local user", ((user_result_fn)user->vtable[8])(user, &ub, &handle) == 0 && handle != 0);
            pass &= ok("u1 completion callback queued on the completion port", ((dispatch_fn)tq->vtable[16])(tq, uq, 1, 0) && g_callbacks == 4);
            typedef int (*user_u64_fn)(object*, void*, unsigned long long*);
            typedef int (*user_dup_fn)(object*, void*, void**);
            typedef void (*user_close_fn)(object*, void*);
            unsigned long long xuid = 0, local = 0;
            void* dup = 0;
            pass &= ok("u3 XUserGetId: the layer's default id", ((user_u64_fn)user->vtable[11])(user, handle, &xuid) == 0 && xuid == 0x0009000000000001ull);
            pass &= ok("u3 XUserGetLocalId: 1", ((user_u64_fn)user->vtable[9])(user, handle, &local) == 0 && local == 1);
            pass &= ok("u3 a foreign handle is E_INVALIDARG", ((user_u64_fn)user->vtable[11])(user, &pass, &xuid) == (int)0x80070057);
            pass &= ok("u4 XUserDuplicateHandle gives the same user", ((user_dup_fn)user->vtable[3])(user, handle, &dup) == 0 && dup == handle);
            ((user_close_fn)user->vtable[4])(user, dup);
            static const unsigned char gt_iid[16] = {0xc0, 0xfa, 0xf4, 0xce, 0x76, 0x76, 0x94, 0x4a,
                                                     0xa1, 0x19, 0x4c, 0x43, 0xf9, 0xeb, 0x5b, 0x74};
            object* gt = 0;
            char tag[16] = {0};
            unsigned long long tag_used = 0;
            typedef int (*gamertag_fn)(object*, void*, unsigned, unsigned long long, char*, unsigned long long*);
            pass &= ok("u5 gamertag interface served", query(user_provider, gt_iid, (void**)&gt) == 0 && gt != 0);
            if (gt) {
                pass &= ok("u5 classic gamertag", ((gamertag_fn)gt->vtable[3])(gt, handle, 0, 16, tag, &tag_used) == 0 && streq(tag, "Player") && tag_used == 7);
                pass &= ok("u5 small buffer: E_NOT_SUFFICIENT_BUFFER with the size", ((gamertag_fn)gt->vtable[3])(gt, handle, 0, 4, tag, &tag_used) == (int)0x8007007A && tag_used == 7);
            }
            typedef int (*user_bool_fn)(object*, void*, unsigned char*);
            typedef int (*user_u32_fn)(object*, void*, unsigned*);
            typedef int (*privilege_fn)(object*, void*, unsigned, unsigned, unsigned char*, unsigned*);
            unsigned char guest = 1, has = 0;
            unsigned age = 0, reason = 9;
            pass &= ok("u6 not a guest, adult", ((user_bool_fn)user->vtable[13])(user, handle, &guest) == 0 && guest == 0 &&
                       ((user_u32_fn)user->vtable[19])(user, handle, &age) == 0 && age == 3);
            pass &= ok("u6 privilege granted (no account policy)", ((privilege_fn)user->vtable[20])(user, handle, 0, 185, &has, &reason) == 0 && has == 1 && reason == 0);
            static const unsigned char gs_provider[16] = {0x58, 0x3f, 0x4c, 0x70, 0x29, 0xe6, 0xc2, 0x4c,
                                                          0xb1, 0x97, 0x30, 0x51, 0x1b, 0x99, 0x6f, 0xe2};
            static const unsigned char gs_iid[16] = {0xaf, 0xf3, 0xff, 0x1b, 0x4a, 0xf1, 0xa3, 0x40,
                                                     0x8e, 0x35, 0x9a, 0xda, 0x90, 0x65, 0x93, 0xf9};
            typedef int (*gs_init_fn)(object*, void*, const char*, unsigned char, async_block*);
            typedef int (*gs_result_fn)(object*, async_block*, void**);
            typedef void (*gs_close_fn)(object*, void*);
            object* gs = 0;
            pass &= ok("s1 game-save provider served", query(gs_provider, gs_iid, (void**)&gs) == 0 && gs != 0);
            {
                /* A service the layer does not offer: refused in every mode, never a stop. */
                static const unsigned char absent[16] = {0xac, 0x12, 0xd1, 0x0d, 0x24, 0x7c, 0x8c, 0x44,
                                                         0xb9, 0x2b, 0x39, 0x60, 0xfb, 0x5b, 0xd3, 0x0c};
                static const unsigned char absent_iid[16] = {0x3c, 0x80, 0x9d, 0xb0, 0x14, 0x24, 0x05, 0x4a,
                                                             0x82, 0xc6, 0x66, 0xdf, 0xdc, 0x9e, 0x9a, 0x44};
                void* none = (void*)1;
                pass &= ok("q1 absent service {0dd112ac-...}: REGDB_E_CLASSNOTREG, null out",
                           query(absent, absent_iid, &none) == (int)0x80040154 && none == 0);
                /* The title's feature query (boot t13-tiling, 297 s): provider == interface id. */
                static const unsigned char feature[16] = {0x87, 0xfe, 0x36, 0x88, 0xb9, 0xed, 0xe3, 0x4f,
                                                          0x8d, 0xad, 0x05, 0xf0, 0xd2, 0xcd, 0x5b, 0x40};
                none = (void*)1;
                pass &= ok("q2 feature query {8836fe87-...}: REGDB_E_CLASSNOTREG (feature unavailable), null out",
                           query(feature, feature, &none) == (int)0x80040154 && none == 0);
            }
            if (gs) {
                async_block sb = {uq, 0, 0, {0}};
                void* save = 0;
                pass &= ok("s2 a config id with a path separator is refused", ((gs_init_fn)gs->vtable[4])(gs, handle, "a\\b", 0, &sb) == (int)0x80070057);
                pass &= ok("s2 a foreign user is refused", ((gs_init_fn)gs->vtable[4])(gs, &pass, "fixture", 0, &sb) == (int)0x80070057);
                pass &= ok("s3 initialize: pending until the work port is dispatched",
                           ((gs_init_fn)gs->vtable[4])(gs, handle, "fixture-config", 0, &sb) == 0 && ((get_status_fn)tq->vtable[3])(tq, &sb, 0) == E_PENDING);
                pass &= ok("s3 folder created by DoWork, provider handed out",
                           ((dispatch_fn)tq->vtable[16])(tq, uq, 0, 0) && ((get_status_fn)tq->vtable[3])(tq, &sb, 0) == 0 &&
                           ((gs_result_fn)gs->vtable[5])(gs, &sb, &save) == 0 && save != 0);
                typedef int (*gs_info_fn)(object*, void*, const char*, void*, unsigned char (*)(const container_info*, void*));
                if (save) {
                    gs_info_fn info = (gs_info_fn)gs->vtable[13];
                    pass &= ok("s4 missing container: S_OK, callback not called", info(gs, save, "Player", 0, on_container) == 0 && g_containers == 0);
                    /* A container is a folder with one file per blob: make one by hand. */
                    static const unsigned short dir[] = {'C',':','\\','w','i','n','d','o','w','s','\\','t','e','m','p','\\',
                        '0','0','0','9','0','0','0','0','0','0','0','0','0','0','0','1','\\',
                        'f','i','x','t','u','r','e','-','c','o','n','f','i','g','\\','S','l','o','t','1',0};
                    static const unsigned short blob[] = {'C',':','\\','w','i','n','d','o','w','s','\\','t','e','m','p','\\',
                        '0','0','0','9','0','0','0','0','0','0','0','0','0','0','0','1','\\',
                        'f','i','x','t','u','r','e','-','c','o','n','f','i','g','\\','S','l','o','t','1','\\','d','a','t','a',0};
                    CreateDirectoryW(dir, 0);
                    void* fh = CreateFileW(blob, 0x40000000, 0, 0, 2 /* CREATE_ALWAYS */, 0x80, 0);
                    DWORD wrote = 0;
                    if (fh != (void*)-1) { WriteFile(fh, "0123456789", 10, &wrote, 0); CloseHandle(fh); }
                    pass &= ok("s4 existing container: one callback with its blob count and size",
                               wrote == 10 && info(gs, save, "Slot1", (void*)7, on_container) == 0 && g_containers == 1 &&
                               g_container.blobs == 1 && g_container.size == 10 && streq(g_container.name, "Slot1") && !g_container.needs_sync);
                    pass &= ok("s4 null callback: E_INVALIDARG", info(gs, save, "Slot1", 0, 0) == (int)0x80070057);
                    /* s5: the write / read path through the title's slots 14..29. */
                    typedef int (*gs_enum_fn)(object*, void*, void*, unsigned char (*)(const container_info*, void*));
                    typedef int (*gs_create_fn)(object*, void*, const char*, void**);
                    typedef void (*gs_close1_fn)(object*, void*);
                    typedef int (*gs_update_fn)(object*, void*, const char*, void**);
                    typedef int (*gs_write_fn)(object*, void*, const char*, const void*, unsigned long long);
                    typedef int (*gs_delete_fn)(object*, void*, const char*);
                    typedef int (*gs_submit_fn)(object*, void*);
                    typedef int (*gs_submit_async_fn)(object*, void*, async_block*);
                    typedef int (*gs_submit_result_fn)(object*, async_block*);
                    typedef int (*gs_blobs_fn)(object*, void*, const char*, void*, unsigned char (*)(const gs_blob_info*, void*));
                    typedef int (*gs_enum_blobs_fn)(object*, void*, void*, unsigned char (*)(const gs_blob_info*, void*));
                    typedef int (*gs_read_fn)(object*, void*, const char**, unsigned*, unsigned long long, gs_blob*);
                    typedef int (*gs_read_async_fn)(object*, void*, const char**, unsigned, async_block*);
                    typedef int (*gs_read_result_fn)(object*, async_block*, unsigned long long, gs_blob*, unsigned*);
                    void* c = 0;
                    void* u = 0;
                    g_containers = 0;
                    pass &= ok("s5 enumerate containers: Slot1 among them",
                               ((gs_enum_fn)gs->vtable[14])(gs, save, 0, on_container) == 0 && g_containers >= 1);
                    pass &= ok("s5 create container and update",
                               ((gs_create_fn)gs->vtable[16])(gs, save, "Slot2", &c) == 0 && c != 0 &&
                               ((gs_update_fn)gs->vtable[23])(gs, c, "Slot 2", &u) == 0 && u != 0);
                    pass &= ok("s5 blob write queued",
                               ((gs_write_fn)gs->vtable[25])(gs, u, "profile", "hello", 5) == 0);
                    pass &= ok("s5 submit writes the container folder and blob", ((gs_submit_fn)gs->vtable[27])(gs, u) == 0);
                    ((gs_close1_fn)gs->vtable[24])(gs, u);
                    g_blobs = 0;
                    pass &= ok("s5 the blob is enumerated with its size",
                               ((gs_blobs_fn)gs->vtable[19])(gs, c, "prof", 0, on_blob) == 0 && g_blobs == 1 && g_blob_size == 5);
                    {
                        static unsigned long long buf[16];
                        const char* names[1] = {"profile"};
                        unsigned count = 1;
                        gs_blob* b = (gs_blob*)buf;
                        pass &= ok("s5 sync read returns the data",
                                   ((gs_read_fn)gs->vtable[20])(gs, c, names, &count, sizeof buf, b) == 0 &&
                                   b[0].size == 5 && b[0].data[0] == 'h' && b[0].data[4] == 'o' && streq(b[0].name, "profile"));
                        const char* missing[1] = {"nothere"};
                        pass &= ok("s5 reading a missing blob: E_GS_BLOB_NOT_FOUND (negative control)",
                                   ((gs_read_fn)gs->vtable[20])(gs, c, missing, &count, sizeof buf, b) == (int)0x80830008);
                        async_block rb = {uq, 0, 0, {0}};
                        unsigned long long need = 0;
                        unsigned got = 0;
                        pass &= ok("s5 async read: begun, then done after dispatch",
                                   ((gs_read_async_fn)gs->vtable[21])(gs, c, names, 1, &rb) == 0 &&
                                   ((dispatch_fn)tq->vtable[16])(tq, uq, 0, 0) && ((get_status_fn)tq->vtable[3])(tq, &rb, 0) == 0 &&
                                   ((get_result_size_fn)tq->vtable[4])(tq, &rb, &need) == 0 && need > 0 && need <= sizeof buf);
                        pass &= ok("s5 async result: one blob with the data",
                                   ((gs_read_result_fn)gs->vtable[22])(gs, &rb, need, b, &got) == 0 && got == 1 &&
                                   b[0].size == 5 && b[0].data[0] == 'h');
                    }
                    pass &= ok("s5 async delete submit",
                               ((gs_update_fn)gs->vtable[23])(gs, c, "Slot 2", &u) == 0 &&
                               ((gs_delete_fn)gs->vtable[26])(gs, u, "profile") == 0);
                    {
                        async_block db = {uq, 0, 0, {0}};
                        pass &= ok("s5 delete applied after dispatch",
                                   ((gs_submit_async_fn)gs->vtable[28])(gs, u, &db) == 0 &&
                                   ((dispatch_fn)tq->vtable[16])(tq, uq, 0, 0) &&
                                   ((gs_submit_result_fn)gs->vtable[29])(gs, &db) == 0);
                    }
                    ((gs_close1_fn)gs->vtable[24])(gs, u);
                    g_blobs = 0;
                    pass &= ok("s5 no blob left", ((gs_enum_blobs_fn)gs->vtable[18])(gs, c, 0, on_blob) == 0 && g_blobs == 0);
                    {
                        /* s6: the title's blob name has spaces ("Save Game Header", written to its
                           "Player" container after the legal terms, boot t9-terms). */
                        static unsigned long long buf[16];
                        const char* names[1] = {"Save Game Header"};
                        unsigned count = 1;
                        gs_blob* b = (gs_blob*)buf;
                        pass &= ok("s6 blob name with spaces written",
                                   ((gs_update_fn)gs->vtable[23])(gs, c, "Slot 2", &u) == 0 &&
                                   ((gs_write_fn)gs->vtable[25])(gs, u, "Save Game Header", "hdr", 3) == 0 &&
                                   ((gs_submit_fn)gs->vtable[27])(gs, u) == 0);
                        ((gs_close1_fn)gs->vtable[24])(gs, u);
                        g_blobs = 0;
                        pass &= ok("s6 it is enumerated and reads back",
                                   ((gs_blobs_fn)gs->vtable[19])(gs, c, "Save ", 0, on_blob) == 0 && g_blobs == 1 &&
                                   g_blob_size == 3 && streq(g_blob_name, "Save Game Header") && ((gs_read_fn)gs->vtable[20])(gs, c, names, &count, sizeof buf, b) == 0 &&
                                   b[0].size == 3 && b[0].data[0] == 'h' && streq(b[0].name, "Save Game Header"));
                        pass &= ok("s6 deleted again",
                                   ((gs_update_fn)gs->vtable[23])(gs, c, "Slot 2", &u) == 0 &&
                                   ((gs_delete_fn)gs->vtable[26])(gs, u, "Save Game Header") == 0 &&
                                   ((gs_submit_fn)gs->vtable[27])(gs, u) == 0);
                        ((gs_close1_fn)gs->vtable[24])(gs, u);
                    }
                    {
                        /* s7: a name with characters a file name cannot hold (':' '*' '%', a trailing
                           dot) round-trips: blobs are stored under an escaped file name. */
                        static unsigned long long buf[16];
                        static const char odd[] = "slot:1 *auto* 100%.";
                        const char* names[1] = {odd};
                        unsigned count = 1;
                        gs_blob* b = (gs_blob*)buf;
                        pass &= ok("s7 escaped blob name written",
                                   ((gs_update_fn)gs->vtable[23])(gs, c, "Slot 2", &u) == 0 &&
                                   ((gs_write_fn)gs->vtable[25])(gs, u, odd, "odd", 3) == 0 &&
                                   ((gs_submit_fn)gs->vtable[27])(gs, u) == 0);
                        ((gs_close1_fn)gs->vtable[24])(gs, u);
                        g_blobs = 0;
                        g_blob_name[0] = 0;
                        pass &= ok("s7 enumerated and read back under its own name",
                                   ((gs_enum_blobs_fn)gs->vtable[18])(gs, c, 0, on_blob) == 0 && g_blobs == 1 &&
                                   streq(g_blob_name, odd) &&
                                   ((gs_read_fn)gs->vtable[20])(gs, c, names, &count, sizeof buf, b) == 0 &&
                                   b[0].size == 3 && b[0].data[0] == 'o' && streq(b[0].name, odd));
                        pass &= ok("s7 deleted again",
                                   ((gs_update_fn)gs->vtable[23])(gs, c, "Slot 2", &u) == 0 &&
                                   ((gs_delete_fn)gs->vtable[26])(gs, u, odd) == 0 &&
                                   ((gs_submit_fn)gs->vtable[27])(gs, u) == 0);
                        ((gs_close1_fn)gs->vtable[24])(gs, u);
                    }
                    {
                        /* s8: invalid blob names are E_INVALIDARG (not a stop): path traversal, a
                           separator, "..", empty, over-long; the update stays usable and empty. */
                        static char longname[301];
                        for (int i = 0; i < 300; i++) longname[i] = 'a';
                        const char* bad_read[1] = {"../evil"};
                        unsigned count = 1;
                        static unsigned long long buf[16];
                        const int inval = (int)0x80070057;
                        pass &= ok("s8 update for the negative controls", ((gs_update_fn)gs->vtable[23])(gs, c, "Slot 2", &u) == 0);
                        pass &= ok("s8 \"../evil\" refused (E_INVALIDARG)", ((gs_write_fn)gs->vtable[25])(gs, u, "../evil", "x", 1) == inval);
                        pass &= ok("s8 \"a\\b\" refused (E_INVALIDARG)", ((gs_write_fn)gs->vtable[25])(gs, u, "a\\b", "x", 1) == inval);
                        pass &= ok("s8 \"..\" refused (E_INVALIDARG)", ((gs_delete_fn)gs->vtable[26])(gs, u, "..") == inval);
                        pass &= ok("s8 empty name refused (E_INVALIDARG)", ((gs_write_fn)gs->vtable[25])(gs, u, "", "x", 1) == inval);
                        pass &= ok("s8 300-char name refused (E_INVALIDARG)", ((gs_write_fn)gs->vtable[25])(gs, u, longname, "x", 1) == inval);
                        pass &= ok("s8 read of \"../evil\" refused (E_INVALIDARG)",
                                   ((gs_read_fn)gs->vtable[20])(gs, c, bad_read, &count, sizeof buf, (gs_blob*)buf) == inval);
                        g_blobs = 0;
                        pass &= ok("s8 the update still submits, nothing written",
                                   ((gs_submit_fn)gs->vtable[27])(gs, u) == 0 &&
                                   ((gs_enum_blobs_fn)gs->vtable[18])(gs, c, 0, on_blob) == 0 && g_blobs == 0);
                        ((gs_close1_fn)gs->vtable[24])(gs, u);
                    }
                    ((gs_close1_fn)gs->vtable[17])(gs, c);
                    ((gs_close_fn)gs->vtable[6])(gs, save);
                }
            }
            async_block nb = {0};
            pass &= ok("u2 XUserAddResult on a block never begun: E_INVALIDARG", ((user_result_fn)user->vtable[8])(user, &nb, &handle) == (int)0x80070057 && handle == 0);
        }
        ((close_fn)tq->vtable[17])(tq, uq);
    }
    object* title = 0;
    unsigned id = 0;
    pass &= ok("p1 title id read from MicrosoftGame.Config", query(title_provider, title_iid, (void**)&title) == 0 && title &&
               ((u32out_fn)title->vtable[3])(title, &id) == 0 && id == 0x1234ABCDu);
    object* pkg = 0;
    char ident[33] = {0};
    pass &= ok("p2 package identifier is the title id in hex", query(package_provider, package_iid, (void**)&pkg) == 0 && pkg &&
               ((strbuf_fn)pkg->vtable[3])(pkg, sizeof ident, ident) == 0 && streq(ident, "1234ABCD"));
    if (pkg) {
        pass &= ok("p2 small buffer is E_NOT_SUFFICIENT_BUFFER", ((strbuf_fn)pkg->vtable[3])(pkg, 8, ident) == (int)0x8007007A);
        pass &= ok("p3 packaged process", ((bool_fn)pkg->vtable[4])(pkg) != 0);
        void* mon = 0;
        pass &= ok("p4 monitor for our identifier", ((monitor_fn)pkg->vtable[5])(pkg, "1234ABCD", 0, 0, 5000, 0, &mon) == 0 && mon);
        void* bad = (void*)1;
        pass &= ok("p4 monitor for another identifier is not found", ((monitor_fn)pkg->vtable[5])(pkg, "FFFFFFFF", 0, 0, 5000, 0, &bad) == (int)0x80070490 && bad == 0);
        progress_t pr = {0};
        if (mon) ((progress_fn)pkg->vtable[7])(pkg, mon, &pr);
        pass &= ok("p5 installation complete, bytes counted", pr.completed && pr.launched && pr.total != 0 && pr.total == pr.installed);
        void* other = 0;
        monitor_fn create = (monitor_fn)pkg->vtable[5];
        register_fn reg = (register_fn)pkg->vtable[9];
        unregister_fn unreg = (unregister_fn)pkg->vtable[10];
        close_monitor_fn close = (close_monitor_fn)pkg->vtable[6];
        u64 token = 0;
        if (!mon || create(pkg, ident, 0, 0, 5000, 0, &other) || reg(pkg, mon, 0, changed, &token))
            finish(0, 0);
        pass &= ok("p5 another monitor cannot unregister this token", !unreg(pkg, other, token, 1));
        pass &= ok("p5 owner unregisters exactly once", unreg(pkg, mon, token, 1) && !unreg(pkg, mon, token, 1));
        close(pkg, mon);
        close(pkg, other);
        int reclaimed = 1;
        for (unsigned i = 0; i < 65; ++i) {
            if (create(pkg, ident, 0, 0, 5000, 0, &mon)) finish(0, 0);
            reclaimed &= reg(pkg, mon, 0, changed, &token) == 0;
            close(pkg, mon);
        }
        pass &= ok("p5 close reclaims notification registrations", reclaimed);
    }
    object* st = 0;
    char path[64] = {0};
    unsigned long long used = 0;
    pass &= ok("p6 persistent storage path from XGR_PERSISTENT_LOCAL_STORAGE", query(storage_provider, storage_iid, (void**)&st) == 0 && st &&
               ((strbuf_used_fn)st->vtable[4])(st, sizeof path, path, &used) == 0 && streq(path, "S:\\fixture") && used == 11);
    /* System provider {e349bd1a-fc20-4e40-b99c-4178cc6b409f}, iid {1861cf2e-e18b-4834-a9f5-b4a4e6efb4cf}:
     * slot 5 = XSystemGetAppSpecificDeviceId as the title calls it (boot m1e: size 45). */
    {
        static const unsigned char sys_provider[16] = {0x1a, 0xbd, 0x49, 0xe3, 0x20, 0xfc, 0x40, 0x4e,
                                                       0xb9, 0x9c, 0x41, 0x78, 0xcc, 0x6b, 0x40, 0x9f};
        static const unsigned char sys_iid[16] = {0x2e, 0xcf, 0x61, 0x18, 0x8b, 0xe1, 0x34, 0x48,
                                                  0xa9, 0xf5, 0xb4, 0xa4, 0xe6, 0xef, 0xb4, 0xcf};
        object* sys = 0;
        char dev[45] = {0};
        unsigned long long dev_used = 0;
        pass &= ok("y1 app-specific device id: 44 characters + NUL in the title's 45-byte buffer",
                   query(sys_provider, sys_iid, (void**)&sys) == 0 && sys &&
                   ((strbuf_used_fn)sys->vtable[5])(sys, sizeof dev, dev, &dev_used) == 0 && dev_used == 45 &&
                   dev[43] == '=' && dev[44] == 0);
        if (sys)
            pass &= ok("y1 a 44-byte buffer is E_NOT_SUFFICIENT_BUFFER",
                       ((strbuf_used_fn)sys->vtable[5])(sys, 44, dev, &dev_used) == (int)0x8007007A);
    }
    object* acc = 0;
    pass &= ok("a1 accessibility provider served", query(access_provider, access_iid, (void**)&acc) == 0 && acc != 0);
    if (acc) {
        void* synth = 0;
        pass &= ok("a2 XSpeechSynthesizerCreate gives a handle", ((synth_fn)acc->vtable[9])(acc, &synth) == 0 && synth != 0);
        pass &= ok("a2 null out pointer is E_POINTER", ((synth_fn)acc->vtable[9])(acc, 0) == (int)0x80004003);
        pass &= ok("a3 no installed voice: callback not called", ((voices_fn)acc->vtable[8])(acc, (void*)0x1234, voice_seen) == 0 && voices_seen == 0);
        pass &= ok("a3 null callback is E_INVALIDARG", ((voices_fn)acc->vtable[8])(acc, 0, 0) == (int)0x80070057);
        typedef int (*default_voice_fn)(object*, void*);
        pass &= ok("a4 SetDefaultVoice on our synthesizer", ((default_voice_fn)acc->vtable[11])(acc, synth) == 0);
        pass &= ok("a4 SetDefaultVoice on a foreign handle is E_INVALIDARG", ((default_voice_fn)acc->vtable[11])(acc, &pass) == (int)0x80070057);
        typedef int (*ssml_fn)(object*, void*, const char*, void**);
        typedef int (*ssize_fn)(object*, void*, unsigned long long*);
        typedef int (*sdata_fn)(object*, void*, unsigned long long, void*, unsigned long long*);
        typedef int (*sclose_fn)(object*, void*);
        void* stream = 0;
        unsigned long long ss = 0, sused = 0;
        unsigned char wave[64] = {0};
        pass &= ok("a5 SSML stream: a 44-byte WAVE file with no samples",
                   ((ssml_fn)acc->vtable[21])(acc, synth, "<speak>hi</speak>", &stream) == 0 && stream &&
                   ((ssize_fn)acc->vtable[15])(acc, stream, &ss) == 0 && ss == 44 &&
                   ((sdata_fn)acc->vtable[16])(acc, stream, sizeof wave, wave, &sused) == 0 && sused == 44 &&
                   wave[0] == 'R' && wave[8] == 'W' && wave[36] == 'd' && wave[40] == 0);
        pass &= ok("a5 small buffer: E_NOT_SUFFICIENT_BUFFER", ((sdata_fn)acc->vtable[16])(acc, stream, 10, wave, &sused) == (int)0x8007007A);
        pass &= ok("a5 close the stream", ((sclose_fn)acc->vtable[14])(acc, stream) == 0);
    }
#ifdef XGR_CALL_SLOT
    put("calling an unimplemented slot\n");
    flush();
    ((slot13_fn)tq->vtable[20])(tq, (void*)0x1111, (void*)0x2222, (void*)0x3333);
    put("slot returned\n");
    finish(1, 0);
#endif
    put("querying\n");
    flush();
    void* object = (void*)1;
    const int hr = query(provider, iid, &object);
    pass &= ok("g4 QueryApiImpl refuses with REGDB_E_CLASSNOTREG", hr == (int)0x80040154);
    pass &= ok("g4 out pointer cleared", object == 0);
    pass &= ok("g4 null out pointer is E_INVALIDARG", query(provider, iid, 0) == (int)0x80070057);
    pass &= ok("g5 UninitializeApiImpl succeeds", uninit() == 0);
    finish(1, pass);
}
