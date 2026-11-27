/* Calls a stub imported by ordinal (NONAME export @7): expect the stub message and exit 86. */
#include "probe_common.h"
__declspec(dllimport) void stub_2(void); /* @7 NONAME in the generated .def */
int start(void) {
    say("loaded\n");
    stub_2();
    say("returned from stub\n");
    ExitProcess(0);
}
