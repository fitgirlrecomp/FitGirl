// Logs the title's OutputDebugString text (diagnostics only).
//
// OutputDebugStringA/W raise DBG_PRINTEXCEPTION_C (0x40010006: info[0] length with the NUL,
// info[1] the text) or DBG_PRINTEXCEPTION_WIDE_C (0x4001000A: info[0..1] the UTF-16 text,
// info[2..3] its ANSI conversion). Proton 10's kernelbase prints neither (no debugstr channel;
// measured 2026-11-28: the title wrote ~50 such strings before exiting with 3 and none appeared
// with WINEDEBUG=+debugstr). install_debug_output_log() adds a vectored handler that copies up to
// 400 characters of each string to stderr as `debug-output: <text>` and always returns
// EXCEPTION_CONTINUE_SEARCH: what the title or Wine does with the exception is unchanged.
#pragma once

#include <rt/diag.hpp>

extern "C" {
__declspec(dllimport) void* AddVectoredExceptionHandler(uint32_t, long (*)(void*));
}

namespace rt {

namespace debug_output_detail {
struct ExceptionRecord {
    uint32_t code, flags;
    ExceptionRecord* next;
    void* address;
    uint32_t params, pad;
    uint64_t info[15];
};
struct Pointers {
    ExceptionRecord* record;
    void* context;
};

inline long handler(void* p) {
    const ExceptionRecord* r = static_cast<Pointers*>(p)->record;
    constexpr uint32_t kAnsi = 0x40010006, kWide = 0x4001000A;
    if (r == nullptr || (r->code != kAnsi && r->code != kWide))
        return 0; // EXCEPTION_CONTINUE_SEARCH
    char text[401];
    uint32_t n = 0;
    if (r->code == kAnsi && r->params >= 2 && r->info[1] != 0) {
        const char* s = reinterpret_cast<const char*>(r->info[1]);
        while (n < 400 && s[n] != 0) {
            text[n] = (s[n] == '\n' || s[n] == '\r') ? ' ' : s[n];
            ++n;
        }
    } else if (r->code == kWide && r->params >= 2 && r->info[1] != 0) {
        const uint16_t* s = reinterpret_cast<const uint16_t*>(r->info[1]);
        while (n < 400 && s[n] != 0) {
            const uint16_t c = s[n];
            text[n] = c == '\n' || c == '\r' ? ' ' : (c < 0x80 ? static_cast<char>(c) : '?');
            ++n;
        }
    }
    while (n > 0 && text[n - 1] == ' ')
        --n;
    text[n] = 0;
    Line().str("debug-output: ").str(text).emit();
    return 0;
}
} // namespace debug_output_detail

// Once per process (callers: DLL attach).
inline void install_debug_output_log() {
    static constinit uint32_t installed = 0;
    if (__atomic_exchange_n(&installed, 1, __ATOMIC_ACQ_REL) == 0)
        AddVectoredExceptionHandler(1, &debug_output_detail::handler);
}

} // namespace rt
