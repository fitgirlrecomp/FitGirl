/* Imports a stub but never calls it: the image must load and exit 0. */
#include "probe_common.h"
__declspec(dllimport) void alpha(void);
void (*volatile keep)(void) = alpha; /* keeps the import */
int start(void) {
    say("loaded\n");
    ExitProcess(0);
}
