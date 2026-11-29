/* Test of our xgameruntime.dll under Wine (own code, no CRT). It follows the title's own
 * sequence: LoadLibrary, resolve the six exports, initialize, then query an interface.
 *   XGR_QUERY=refuse: QueryApiImpl answers REGDB_E_CLASSNOTREG and clears the out pointer:
 *                     exit 0, stdout = expected-xgr-refuse.txt
 *   XGR_QUERY unset:  QueryApiImpl logs the GUIDs and ends the process with 86
 */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);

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
    object* acc = 0;
    pass &= ok("a1 accessibility provider served", query(access_provider, access_iid, (void**)&acc) == 0 && acc != 0);
    if (acc) {
        void* synth = 0;
        pass &= ok("a2 XSpeechSynthesizerCreate gives a handle", ((synth_fn)acc->vtable[9])(acc, &synth) == 0 && synth != 0);
        pass &= ok("a2 null out pointer is E_POINTER", ((synth_fn)acc->vtable[9])(acc, 0) == (int)0x80004003);
        pass &= ok("a3 no installed voice: callback not called", ((voices_fn)acc->vtable[8])(acc, (void*)0x1234, voice_seen) == 0 && voices_seen == 0);
        pass &= ok("a3 null callback is E_INVALIDARG", ((voices_fn)acc->vtable[8])(acc, 0, 0) == (int)0x80070057);
    }
#ifdef XGR_CALL_SLOT
    put("calling an unimplemented slot\n");
    flush();
    ((slot13_fn)tq->vtable[13])(tq, (void*)0x1111, (void*)0x2222, (void*)0x3333);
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
