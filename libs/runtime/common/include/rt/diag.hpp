// Diagnostics shared by the runtime replacement DLLs (xmem.dll, xgameruntime.dll, ...).
//
// Freestanding: no CRT and no standard library. Every line goes to stderr in a single
// WriteFile call, so lines from different threads do not interleave.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace rt {
using HANDLE = void*;
using BOOL = int;
using DWORD = unsigned long; // 32-bit on Windows x64 (LLP64)
} // namespace rt

extern "C" {
__declspec(dllimport) rt::HANDLE GetStdHandle(rt::DWORD);
__declspec(dllimport) rt::BOOL WriteFile(rt::HANDLE, const void*, rt::DWORD, rt::DWORD*, void*);
[[noreturn]] __declspec(dllimport) void ExitProcess(unsigned);
__declspec(dllimport) void* GetModuleHandleW(const wchar_t*);
}

namespace rt {

// Exit code of a diagnostic stub; the same contract as cmake/StubDll.cmake.
inline constexpr unsigned kStubExitCode = 86;

class Line {
public:
    Line& str(const char* s) {
        while (*s && len_ < sizeof buf_ - 1)
            buf_[len_++] = *s++;
        return *this;
    }
    Line& hex(uint64_t v) { return str("0x").hex_digits(v, 16); }
    Line& hex_digits(uint64_t v, int digits) {
        char tmp[16];
        for (int i = digits - 1; i >= 0; --i) {
            tmp[i] = "0123456789abcdef"[v & 0xf];
            v >>= 4;
        }
        for (int i = 0; i < digits && len_ < sizeof buf_ - 1; ++i)
            buf_[len_++] = tmp[i];
        return *this;
    }
    Line& dec(uint64_t v) {
        char tmp[20];
        int n = 0;
        do {
            tmp[n++] = static_cast<char>('0' + v % 10);
            v /= 10;
        } while (v != 0);
        while (n > 0 && len_ < sizeof buf_ - 1)
            buf_[len_++] = tmp[--n];
        return *this;
    }
    // A UTF-16 string, ASCII only (other code units print as '?'), or "null".
    Line& wstr(const wchar_t* s) {
        if (s == nullptr)
            return str("null");
        for (; *s && len_ < sizeof buf_ - 1; ++s)
            buf_[len_++] = *s >= 0x20 && *s < 0x7f ? static_cast<char>(*s) : '?';
        return *this;
    }
    Line& kv(const char* key, uint64_t v) { return str(" ").str(key).str("=").hex(v); }
    // A GUID in registry form, or "null".
    Line& guid(const void* p) {
        if (p == nullptr)
            return str("null");
        const auto* b = static_cast<const unsigned char*>(p);
        const uint32_t d1 = b[0] | b[1] << 8 | b[2] << 16 | static_cast<uint32_t>(b[3]) << 24;
        const uint32_t d2 = b[4] | b[5] << 8;
        const uint32_t d3 = b[6] | b[7] << 8;
        str("{").hex_digits(d1, 8).str("-").hex_digits(d2, 4).str("-").hex_digits(d3, 4).str("-");
        for (int i = 8; i < 16; ++i) {
            if (i == 10)
                str("-");
            hex_digits(b[i], 2);
        }
        return str("}");
    }
    void emit() {
        buf_[len_++] = '\n';
        DWORD written = 0;
        WriteFile(GetStdHandle(static_cast<DWORD>(-12)), buf_, static_cast<DWORD>(len_), &written,
                  nullptr);
    }

private:
    char buf_[512];
    size_t len_ = 0;
};

// [base, end) of the process's main image (the title's exe).
inline void main_image(uint64_t& base, uint64_t& end) {
    const auto* b = static_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    base = end = 0;
    if (b == nullptr)
        return;
    const uint32_t pe = *reinterpret_cast<const uint32_t*>(b + 0x3c);
    const uint32_t size_of_image = *reinterpret_cast<const uint32_t*>(b + pe + 24 + 56);
    base = reinterpret_cast<uint64_t>(b);
    end = base + size_of_image;
}

// Appends " stack=[...]": the qwords in the `depth` slots from `slot` up whose values lie in
// the main image. These are return-address candidates (a heuristic, not an unwind), so a log
// line can name the title's call sites behind a shared helper.
inline Line& stack_hint(Line& l, const void* slot, int depth) {
    uint64_t base = 0, end = 0;
    main_image(base, end);
    l.str(" stack=[");
    const auto* q = static_cast<const uint64_t*>(slot);
    bool first = true;
    for (int i = 0; i < depth; ++i) {
        if (q[i] >= base && q[i] < end) {
            if (!first)
                l.str(",");
            l.str("+").hex_digits(q[i] - base, 8);
            first = false;
        }
    }
    return l.str("]");
}

// Logs the first `full` events, then every event whose count is a power of two.
inline bool should_log(uint64_t n, uint64_t full) {
    return n <= full || (n & (n - 1)) == 0;
}
inline uint64_t bump(uint64_t* counter) {
    return __atomic_add_fetch(counter, 1, __ATOMIC_RELAXED);
}

// An export whose semantics are not implemented: log the caller and the first four integer
// arguments (rcx, rdx, r8, r9), then end the process. It never returns a guessed value.
[[noreturn]] inline void stub(const char* dll, const char* name, void* caller, uint64_t a,
                              uint64_t b, uint64_t c, uint64_t d) {
    Line()
        .str("harness-stub: ")
        .str(dll)
        .str("!")
        .str(name)
        .str(" called (unimplemented), return address ")
        .hex(reinterpret_cast<uint64_t>(caller))
        .str(", rcx=")
        .hex(a)
        .str(" rdx=")
        .hex(b)
        .str(" r8=")
        .hex(c)
        .str(" r9=")
        .hex(d)
        .emit();
    ExitProcess(kStubExitCode);
}

} // namespace rt

// Defines an exported diagnostic stub.
#define RT_STUB(dll, name)                                                                         \
    extern "C" void name(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {                         \
        ::rt::stub(dll, #name, __builtin_return_address(0), a, b, c, d);                           \
    }
