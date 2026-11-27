// The few CRT symbols the compiler may emit calls to (struct copies, zeroing) in the
// freestanding runtime DLLs. Compiled into each DLL.
#include <stddef.h>

extern "C" {
void* memset(void* dst, int c, size_t n) {
    auto* p = static_cast<unsigned char*>(dst);
    while (n--)
        *p++ = static_cast<unsigned char>(c);
    return dst;
}
void* memcpy(void* dst, const void* src, size_t n) {
    auto* d = static_cast<unsigned char*>(dst);
    const auto* s = static_cast<const unsigned char*>(src);
    while (n--)
        *d++ = *s++;
    return dst;
}
void* memmove(void* dst, const void* src, size_t n) {
    auto* d = static_cast<unsigned char*>(dst);
    const auto* s = static_cast<const unsigned char*>(src);
    if (d < s || d >= s + n) {
        while (n--)
            *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--)
            *--d = *--s;
    }
    return dst;
}
}

// The MSVC ABI expects this symbol in any image that uses floating point.
extern "C" int _fltused = 0;
