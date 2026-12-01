/* Test of our xapu.dll and chad.dll under Wine (own code, no CRT), with the title's arguments
 * (boot s12). stdout = expected-audio.txt, exit 0. */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);

typedef int (*xapu_connect_fn)(void*, void**, void**);
typedef unsigned (*xapu_count_fn)(const void*, unsigned);
typedef int (*xapu_enqueue_fn)(const void*, const unsigned*, unsigned);
typedef int (*dsp_connect_fn)(void*, unsigned, unsigned, unsigned, unsigned, void**);

static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }

void start(void) {
    static const unsigned short xapu_name[] = {'x', 'a', 'p', 'u', '.', 'd', 'l', 'l', 0};
    static const unsigned short chad_name[] = {'c', 'h', 'a', 'd', '.', 'd', 'l', 'l', 0};
    void* xapu = LoadLibraryW(xapu_name);
    void* chad = LoadLibraryW(chad_name);
    int pass = ok("u0 xapu.dll and chad.dll loaded", xapu && chad);
    if (!pass) finish(1, 0);
    xapu_connect_fn connect = (xapu_connect_fn)GetProcAddress(xapu, "XApuConnect");
    xapu_count_fn count = (xapu_count_fn)GetProcAddress(xapu, "XApuGetResultCount");
    dsp_connect_fn dsp_connect = (dsp_connect_fn)GetProcAddress(chad, "XDspConnectWithMaximumStreamLimit");
    pass &= ok("u0 exports resolve", connect && count && dsp_connect);
    if (!pass) finish(1, 0);
    unsigned char info[16] = {0};
    void* shared = 0;
    void* connection = 0;
    pass &= ok("u1 XApuConnect null out pointers: E_POINTER", connect(info, 0, &connection) == (int)0x80004003);
    pass &= ok("u1 XApuConnect: shared region and connection", connect(info, &shared, &connection) == 0 && shared && connection);
    int zero = 1;
    for (unsigned i = 0; shared && i < 0x104000; i += 64) zero &= ((unsigned char*)shared)[i] == 0;
    pass &= ok("u1 the region the title indexes (0x104000 bytes) is zeroed and writable", zero && (((volatile unsigned char*)shared)[0x103fff] = 7) == 7);
    pass &= ok("u2 no command executed: no result", count(connection, 0) == 0);
    {
        /* The title's type 1 (open slot 7) and type 2 (close) commands, queue 0. */
        xapu_enqueue_fn enqueue = (xapu_enqueue_fn)GetProcAddress(xapu, "XApuEnqueueCommand");
        unsigned open_cmd[14] = {1, 7, 0, 0, 0, 0, 0x5a00};
        unsigned close_cmd[3] = {2, 7, 0};
        pass &= ok("u4 XApuEnqueueCommand resolves", enqueue != 0);
        if (enqueue) {
            pass &= ok("u4 null command: E_POINTER", enqueue(connection, 0, 0) == (int)0x80004003);
            pass &= ok("u4 open and close are queued", enqueue(connection, open_cmd, 0) == 0 && enqueue(connection, close_cmd, 0) == 0);
            pass &= ok("u4 queued commands are not executed: still no result", count(connection, 0) == 0);
        }
    }
    static unsigned char dsp_memory[0x60000];
    void* dsp = 0;
    pass &= ok("u3 XDspConnect with a null out pointer: E_POINTER", dsp_connect(dsp_memory, 0x60000, 30, 128, 1, 0) == (int)0x80004003);
    pass &= ok("u3 XDspConnect with no memory: E_INVALIDARG", dsp_connect(0, 0x60000, 30, 128, 1, &dsp) == (int)0x80070057);
    pass &= ok("u3 XDspConnect with the title's arguments: S_OK", dsp_connect(dsp_memory, 0x60000, 30, 128, 1, &dsp) == 0 && dsp);
    {
        /* u4: XDspActivate, as the title's wrapper exe+0x1411d4720 calls it: no DSP runs streams
           here, so it fails (the title then treats the stream as not activated) and leaves both
           outputs untouched. */
        typedef int (*dsp_activate_fn)(void*, const unsigned*, void*, void*);
        dsp_activate_fn activate = (dsp_activate_fn)GetProcAddress(chad, "XDspActivate");
        unsigned params[8] = {1, 0, 0x400, 2, 0x100, 0, 0, 0};
        unsigned long long out_a = 0x1111, out_b = 0x2222;
        int hr = activate ? activate(dsp, params, &out_a, &out_b) : 0;
        pass &= ok("u4 XDspActivate: fails (E_FAIL), outputs untouched",
                   hr == (int)0x80004005 && out_a == 0x1111 && out_b == 0x2222);
    }
#ifdef AUDIO_PAST_REGION
    put("writing past the shared region\n");
    flush();
    ((volatile unsigned char*)shared)[4u << 20] = 1; /* the guard page: must fault */
    finish(1, 0);
#endif
    finish(1, pass);
}
