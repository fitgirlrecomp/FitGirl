/* Calls an exploratory stub (gamma => 0x2a) twice, prints the value, then calls a failing
 * stub: expect two ASSUMED log lines, value=42 on stdout, then the failure and exit 86. */
#include "probe_common.h"
__declspec(dllimport) unsigned long long gamma(void);
__declspec(dllimport) void alpha(void);
int start(void) {
    say("loaded\n");
    unsigned long long v = gamma();
    v = gamma();
    say(v == 42 ? "value=42\n" : "value=WRONG\n");
    alpha();
    say("returned from stub\n");
    ExitProcess(0);
}
