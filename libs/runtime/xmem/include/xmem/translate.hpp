// Translation of XMemVirtualAlloc requests into host (Win32 VirtualAlloc2) requests.
//
// Pure and freestanding: only <stdint.h>, no Windows headers, no standard library. It is
// compiled into xmem.dll (PE, x86_64-pc-windows-msvc, no CRT) and into the native unit tests.
//
// Evidence status of the console encoding (docs/research/xmem-virtualalloc-estudo.md):
//   - argument order (base, size, kind, flags, protect): partially verified. The game's
//     first call (boot-20261127T024524Z-args1) passes rcx=0, rdx=24 GiB, r8=0x20402000,
//     r9=0x21, which fits this order.
//   - meaning of the console bits in `kind`, `flags` and `protect`: hypothesis. It comes
//     from reading VIctory (GPL-3, not copied) and is consistent with that call.
#pragma once

#include <stdint.h>

namespace xmem {

// Host constants (Win32 values, not console values).
inline constexpr uint32_t kMemCommit = 0x1000;
inline constexpr uint32_t kMemReserve = 0x2000;
inline constexpr uint32_t kMemReplacePlaceholder = 0x4000;
inline constexpr uint32_t kMemReservePlaceholder = 0x40000;
inline constexpr uint32_t kPageNoAccess = 0x01;

// Console additions to `kind`. On the host 0x20000000 is MEM_LARGE_PAGES (needs a
// privilege) and 0x00400000 is MEM_PHYSICAL (AWE): neither may reach VirtualAlloc2.
inline constexpr uint32_t kKindPages2M = 0x20000000;
inline constexpr uint32_t kKindPages64KBit = 0x00400000;
inline constexpr uint32_t kKindPages64K = kKindPages2M | kKindPages64KBit;
// Host protection constants and PAGE_GUARD. The console bits above them (0x200 uncached,
// 0x400 write-combined, 0x800 and up GPU access) are dropped: on this host the GPU side
// does not read title memory through those attributes.
inline constexpr uint32_t kHostProtectionMask = 0x1ff;
// `flags`: bit 2 asks for an address below 4 GiB; bits 12..14 limit the address to
// 47 - field bits (field 0: 40 bits).
inline constexpr uint64_t kFlags32Bit = 0x4;
inline constexpr unsigned kFlagsAddressFieldShift = 12;
inline constexpr uint64_t kFlagsKnownMask = 0x3 | kFlags32Bit | (uint64_t{7} << 12);

inline constexpr uint64_t kGiB = uint64_t{1} << 30;
inline constexpr uint64_t k2MiB = uint64_t{2} << 20;

enum class PageClass : uint8_t { k4K, k64K, k2M };

enum class Action : uint8_t {
    kAllocate,        // call VirtualAlloc2 with `host_*`
    kKeepPlaceholder, // the range already is a placeholder of 64 KiB pages: return `base`
};

struct HostRequest {
    Action action = Action::kAllocate;
    PageClass pages = PageClass::k4K;
    bool placeholder = false; // reserved as a host placeholder (takes physical pages later)
    bool constrained = false; // pass MEM_ADDRESS_REQUIREMENTS (only when base == null)
    uint32_t host_kind = 0;
    uint32_t host_protect = 0;
    uint64_t lowest = 0;        // inclusive; 0 lets the host choose from its lowest address
    uint64_t highest = 0;       // inclusive last byte
    uint64_t alignment = 0;     // 0: host allocation granularity
    uint64_t unknown_flags = 0; // `flags` bits with no known meaning, for the log
};

constexpr PageClass page_class(uint32_t kind) {
    if ((kind & kKindPages64K) == kKindPages64K)
        return PageClass::k64K;
    if ((kind & kKindPages2M) != 0)
        return PageClass::k2M;
    return PageClass::k4K;
}

// Address window [lowest, highest] that `flags` allow. Outside the 32-bit case the window
// starts at 4 GiB, so the large pools leave the low 4 GiB to 32-bit requests.
constexpr void address_window(uint64_t flags, uint64_t& lowest, uint64_t& highest) {
    if ((flags & kFlags32Bit) != 0) {
        lowest = 0;
        highest = 0xffffffffull;
        return;
    }
    const unsigned field = static_cast<unsigned>((flags >> kFlagsAddressFieldShift) & 7);
    const unsigned bits = field == 0 ? 40u : 47u - field;
    lowest = 4 * kGiB;
    highest = (uint64_t{1} << bits) - 1;
}

constexpr HostRequest translate(bool base_is_null, uint32_t kind, uint64_t flags,
                                uint32_t protect) {
    HostRequest r;
    r.pages = page_class(kind);
    r.unknown_flags = flags & ~kFlagsKnownMask;
    uint32_t host_kind = kind & ~kKindPages64K;
    uint32_t host_protect = protect & kHostProtectionMask;
    if (host_protect == 0)
        host_protect = kPageNoAccess;

    r.placeholder = r.pages == PageClass::k64K && (kind & kMemCommit) == 0;
    if (r.placeholder) {
        if ((kind & kMemReplacePlaceholder) != 0) {
            // The title turns part of a placeholder it split into a reservation of its own.
            // Here physical pages are always mapped one 64 KiB view per page, so the part
            // can stay a placeholder (hypothesis: no console semantics are lost).
            r.action = Action::kKeepPlaceholder;
            return r;
        }
        host_kind = (host_kind | kMemReserve | kMemReservePlaceholder);
        host_protect = kPageNoAccess; // a placeholder takes no protection
    }
    if (base_is_null) {
        r.constrained = true;
        host_kind |= kMemReserve; // the host needs a reservation to choose an address
        address_window(flags, r.lowest, r.highest);
        if (r.pages == PageClass::k2M)
            r.alignment = k2MiB;
    }
    r.host_kind = host_kind;
    r.host_protect = host_protect;
    return r;
}

// The game's first call, observed at boot (rcx=0, rdx=0x600000000, r8=0x20402000, r9=0x21;
// protect was not captured, so it is assumed here as PAGE_READWRITE).
static_assert(translate(true, 0x20402000, 0x21, 0x04).placeholder);
static_assert(translate(true, 0x20402000, 0x21, 0x04).host_kind ==
              (kMemReserve | kMemReservePlaceholder));
static_assert(translate(true, 0x20402000, 0x21, 0x04).highest == (uint64_t{1} << 40) - 1);

} // namespace xmem
