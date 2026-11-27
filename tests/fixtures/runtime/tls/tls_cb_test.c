/* TLS callbacks of tlscb.dll (loaded at startup through its imports).
 * Exit code: 0 PASS, 1 mismatch, 2 API failure or timeout. */
#include "common.h"

__declspec(dllimport) int tlscb_get(void);
__declspec(dllimport) void tlscb_set(int);
__declspec(dllimport) long tlscb_count(unsigned reason);
__declspec(dllimport) long tlscb_callback_before_entry(void);
__declspec(dllimport) long tlscb_attach_saw_wrong_value(void);

struct worker { int initial, reread; };

static DWORD worker_main(void* arg) {
    struct worker* w = arg;
    w->initial = tlscb_get();
    tlscb_set(99);
    w->reread = tlscb_get();
    return 0;
}

int start(void) {
    int pass = 1, api_ok = 1;
    pass &= check("process attach callbacks", tlscb_count(1), 1);
    pass &= check("callback ran before entry point", tlscb_callback_before_entry(), 1);
    const long attach_before = tlscb_count(2), detach_before = tlscb_count(3);

    struct worker w = {-1, -1};
    api_ok &= join(CreateThread(0, 0, worker_main, &w, 0, 0));
    pass &= check("worker initial", w.initial, 11);
    pass &= check("worker reread", w.reread, 99);
    pass &= check("thread attach callbacks for the worker", tlscb_count(2) - attach_before, 1);
    pass &= check("thread detach callbacks for the worker", tlscb_count(3) - detach_before, 1);
    pass &= check("attach callbacks that saw TLS != 11", tlscb_attach_saw_wrong_value(), 0);
    pass &= check("main value", tlscb_get(), 11);
    finish(api_ok, pass);
}
