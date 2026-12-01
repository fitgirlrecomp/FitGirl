// Bookkeeping of physical pages for xmem.dll: page number -> (section, page index).
//
// Pure and freestanding (<stdint.h> only), shared by xmem.dll and the native unit tests.
// The section is an opaque handle value, and the caller provides the per-allocation
// bitmaps, so this table never allocates memory.
//
// Page numbers count 4 KiB frames, so a 64 KiB page's number is a multiple of 16. Numbers
// stay below 2^25. That keeps them representable as a 21-bit `number >> 4`, which the game
// is said to store (hypothesis from VIctory's notes, not verified here).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace xmem {

inline constexpr uint64_t kPhysicalPageSize = uint64_t{64} << 10;
inline constexpr uint64_t kFramesPerPage = kPhysicalPageSize >> 12; // 16
inline constexpr uint64_t kFirstPageNumber = kFramesPerPage;        // 0 means "no page"
inline constexpr uint64_t kPageNumberLimit = uint64_t{1} << 25;

constexpr uint64_t bitmap_words(uint64_t pages) {
    return (pages + 63) / 64;
}

template <size_t Capacity>
class PageTable {
public:
    struct Allocation {
        uint64_t first = 0; // page number of page 0
        uint64_t count = 0;
        uint64_t live = 0;
        uintptr_t section = 0;
        uint64_t* bits = nullptr; // bitmap_words(count) words, 1 = allocated
    };

    // Takes numbers for `count` pages and records them. `bits` must hold
    // bitmap_words(count) words; it is filled here. Returns the first number, or 0 when
    // the numbers or the table run out.
    uint64_t add(uint64_t count, uintptr_t section, uint64_t* bits) {
        if (count == 0 || size_ == Capacity || bits == nullptr)
            return 0;
        if (count > (kPageNumberLimit - next_) / kFramesPerPage)
            return 0;
        const uint64_t first = next_;
        next_ += count * kFramesPerPage;
        for (uint64_t w = 0; w < bitmap_words(count); ++w)
            bits[w] = ~uint64_t{0};
        if (count % 64 != 0)
            bits[count / 64] = (uint64_t{1} << (count % 64)) - 1;
        // Numbers only grow, so appending keeps the table sorted by `first`.
        entries_[size_++] = Allocation{first, count, count, section, bits};
        return first;
    }

    // Finds the section and page index of a live page.
    bool lookup(uint64_t number, uintptr_t& section, uint64_t& index) const {
        const Allocation* a = find(number);
        if (a == nullptr)
            return false;
        section = a->section;
        index = (number - a->first) / kFramesPerPage;
        return true;
    }

    // True when `number` is a page that is allocated now (not released).
    bool is_live(uint64_t number) const {
        const Allocation* a = find(number);
        if (a == nullptr)
            return false;
        const uint64_t index = (number - a->first) / kFramesPerPage;
        return index < a->count && (a->bits[index / 64] >> (index % 64)) & 1;
    }

    struct Released {
        bool known = false;
        uintptr_t close_section = 0;   // nonzero: the allocation's last page went, close it
        uint64_t* free_bits = nullptr; // with close_section: the bitmap the caller gave
    };

    Released release(uint64_t number) {
        Allocation* a = find(number);
        if (a == nullptr)
            return {};
        const uint64_t index = (number - a->first) / kFramesPerPage;
        a->bits[index / 64] &= ~(uint64_t{1} << (index % 64));
        if (--a->live != 0)
            return {true, 0, nullptr};
        const Released r{true, a->section, a->bits};
        const size_t at = static_cast<size_t>(a - entries_);
        for (size_t i = at; i + 1 < size_; ++i)
            entries_[i] = entries_[i + 1];
        --size_;
        return r;
    }

    size_t allocations() const { return size_; }

private:
    Allocation* find(uint64_t number) {
        return const_cast<Allocation*>(static_cast<const PageTable*>(this)->find(number));
    }
    const Allocation* find(uint64_t number) const {
        if (number % kFramesPerPage != 0)
            return nullptr;
        size_t lo = 0, hi = size_; // first entry with first > number
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (entries_[mid].first <= number)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo == 0)
            return nullptr;
        const Allocation& a = entries_[lo - 1];
        const uint64_t index = (number - a.first) / kFramesPerPage;
        if (index >= a.count)
            return nullptr;
        if ((a.bits[index / 64] >> (index % 64) & 1) == 0)
            return nullptr;
        return &a;
    }

    Allocation entries_[Capacity] = {};
    size_t size_ = 0;
    uint64_t next_ = kFirstPageNumber;
};

} // namespace xmem
