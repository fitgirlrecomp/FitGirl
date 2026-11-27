/* Calls a failing stub with four known integer arguments: the stub log must show them as
 * rcx, rdx, r8, r9 (Windows x64 convention). */
#include "probe_common.h"
__declspec(dllimport) void beta(unsigned long long, unsigned long long, unsigned long long,
                                unsigned long long);
int start(void) {
    say("loaded\n");
    beta(0x1111, 0x2222000000000000ULL, 0x3000, 0x4);
    say("returned from stub\n");
    ExitProcess(0);
}
