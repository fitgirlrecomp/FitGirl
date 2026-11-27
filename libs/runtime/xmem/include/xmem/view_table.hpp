// Views of physical pages that xmem.dll has mapped: view base -> (section, first page index,
// page count). Lets one view show a run of consecutive pages of one section, instead of one
// view per page, and still lets a single page inside it be replaced (the view is unmapped and
// its remaining parts mapped again from the recorded section offsets).
//
// Pure and freestanding (<stdint.h> only), shared by xmem.dll and the native unit tests: an open
// addressing hash table over caller-provided storage, keyed by the (non-zero) view base.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace xmem {

struct View {
    uint64_t base = 0; // 0: empty slot
    uint64_t section = 0;
    uint64_t index = 0; // page index of the first page inside the section
    uint64_t pages = 0;
};

class ViewTable {
public:
    // `slots` entries of storage, zeroed; `slots` must be a power of two.
    void init(View* storage, uint64_t slots) {
        slots_ = storage;
        mask_ = slots - 1;
        used_ = 0;
    }
    uint64_t size() const { return used_; }
    uint64_t capacity() const { return mask_ + 1; }

    // False when the base is already present or the table is too full (75% load).
    bool insert(const View& v) {
        if (slots_ == nullptr || v.base == 0 || (used_ + 1) * 4 > capacity() * 3)
            return false;
        // Probe to an empty slot (the base may sit past a tombstone), reuse the first tombstone.
        View* reuse = nullptr;
        for (uint64_t i = hash(v.base), n = 0; n <= mask_; i = (i + 1) & mask_, ++n) {
            View& s = slots_[i];
            if (s.base == v.base)
                return false;
            if (s.base == kTombstone && reuse == nullptr)
                reuse = &s;
            if (s.base == 0) {
                *(reuse != nullptr ? reuse : &s) = v;
                ++used_;
                return true;
            }
        }
        if (reuse == nullptr)
            return false;
        *reuse = v;
        ++used_;
        return true;
    }

    bool find(uint64_t base, View& out) const {
        const View* s = slot(base);
        if (s == nullptr)
            return false;
        out = *s;
        return true;
    }

    bool erase(uint64_t base) {
        View* s = slot(base);
        if (s == nullptr)
            return false;
        *s = View{kTombstone, 0, 0, 0};
        --used_;
        return true;
    }

private:
    static constexpr uint64_t kTombstone = ~uint64_t{0};

    uint64_t hash(uint64_t base) const {
        // Bases are 64 KiB aligned: drop the zero bits, then mix.
        uint64_t x = base >> 16;
        x ^= x >> 31;
        x *= 0x9e3779b97f4a7c15ull;
        return (x ^ (x >> 29)) & mask_;
    }

    View* slot(uint64_t base) const {
        if (slots_ == nullptr || base == 0 || base == kTombstone)
            return nullptr;
        for (uint64_t i = hash(base), n = 0; n <= mask_; i = (i + 1) & mask_, ++n) {
            View& s = slots_[i];
            if (s.base == base)
                return &s;
            if (s.base == 0)
                return nullptr;
        }
        return nullptr;
    }

    View* slots_ = nullptr;
    uint64_t mask_ = 0;
    uint64_t used_ = 0;
};

} // namespace xmem
