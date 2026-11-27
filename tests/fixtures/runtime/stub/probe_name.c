/* Calls a stub imported by name: expect the stub message and exit 86. */
#include "probe_common.h"
__declspec(dllimport) void alpha(void);
int start(void) {
    say("loaded\n");
    alpha();
    say("returned from stub\n"); /* must never print */
    ExitProcess(0);
}
