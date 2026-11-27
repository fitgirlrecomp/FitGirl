// GUIDs for the runtime DLLs, written in registry form ("073b7dcb-1fcf-4030-94be-e3c9eb623428"),
// the same text the logs print. That way an id copied from a log or a header cannot be
// mistyped byte by byte.
//
// Pure and freestanding (<stdint.h> only): it is used by the PE DLLs and by the native unit
// tests (tests/test_runtime_guid.cpp). A malformed string fails at compile time, because
// parse() is consteval.
#pragma once

#include <stdint.h>

namespace rt {

struct Guid {
    uint32_t d1;
    uint16_t d2, d3;
    uint8_t d4[8];
};
static_assert(sizeof(Guid) == 16);

namespace detail {
// Not constexpr and never defined: reaching it inside a consteval function is a
// compile-time error that names the problem.
void guid_error(const char* why);

consteval int hex_digit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    detail::guid_error("rt::guid: not a hex digit");
    return 0;
}
consteval uint64_t hex(const char* s, int from, int digits) {
    uint64_t v = 0;
    for (int i = 0; i < digits; ++i)
        v = v << 4 | static_cast<uint64_t>(hex_digit(s[from + i]));
    return v;
}
} // namespace detail

// "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx", optionally inside braces.
template <unsigned N>
consteval Guid guid(const char (&text)[N]) {
    static_assert(N == 37 || N == 39, "rt::guid: expected 36 characters, or 38 with braces");
    const char* s = text + (N == 39 ? 1 : 0);
    if (s[8] != '-' || s[13] != '-' || s[18] != '-' || s[23] != '-')
        detail::guid_error("rt::guid: dashes expected at 8, 13, 18, 23");
    if (N == 39 && (text[0] != '{' || text[37] != '}'))
        detail::guid_error("rt::guid: unbalanced braces");
    Guid g{};
    g.d1 = static_cast<uint32_t>(detail::hex(s, 0, 8));
    g.d2 = static_cast<uint16_t>(detail::hex(s, 9, 4));
    g.d3 = static_cast<uint16_t>(detail::hex(s, 14, 4));
    g.d4[0] = static_cast<uint8_t>(detail::hex(s, 19, 2));
    g.d4[1] = static_cast<uint8_t>(detail::hex(s, 21, 2));
    for (int i = 0; i < 6; ++i)
        g.d4[2 + i] = static_cast<uint8_t>(detail::hex(s, 24 + 2 * i, 2));
    return g;
}

constexpr bool operator==(const Guid& a, const Guid& b) {
    if (a.d1 != b.d1 || a.d2 != b.d2 || a.d3 != b.d3)
        return false;
    for (int i = 0; i < 8; ++i)
        if (a.d4[i] != b.d4[i])
            return false;
    return true;
}

// Compares 16 bytes in memory (a GUID the caller passed) with `g`. The in-memory layout is
// little-endian d1, d2, d3, then d4 in order, which is the layout on x86-64.
inline bool same(const void* p, const Guid& g) {
    const auto* b = static_cast<const uint8_t*>(p);
    const uint32_t d1 =
        uint32_t{b[0]} | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24;
    const uint16_t d2 = static_cast<uint16_t>(b[4] | b[5] << 8);
    const uint16_t d3 = static_cast<uint16_t>(b[6] | b[7] << 8);
    if (d1 != g.d1 || d2 != g.d2 || d3 != g.d3)
        return false;
    for (int i = 0; i < 8; ++i)
        if (b[8 + i] != g.d4[i])
            return false;
    return true;
}

inline constexpr Guid kIUnknown = guid("00000000-0000-0000-c000-000000000046");

} // namespace rt
