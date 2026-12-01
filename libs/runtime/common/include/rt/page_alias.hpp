// GPU-only page mappings as CPU aliases (d3d12_xs queue slot 31). The title maps 64 KiB pages of
// its physical page pool at GPU virtual addresses that have no CPU mapping; the pool itself is a
// CPU view of the same physical pages (the title maps it with XMemMapPhysicalPages right before
// registering it with device slot 74). This table answers, for a GPU address range, the CPU
// address of the pool pages that back it when they are consecutive, so the layer can import that
// CPU range where the GPU address itself cannot be imported.
//
// Open addressing with linear probing and backward-shift deletion (no tombstones), keyed by VA
// page; fixed capacity, no allocation. Not thread-safe: the caller locks. Pure and freestanding
// (<stdint.h> only); unit-tested natively (tests/test_page_alias.cpp).
#pragma once

#include <stdint.h>

namespace rt {

template <uint32_t kLog2Capacity> class PageAliasTable {
public:
    static constexpr uint32_t kPageShift = 16; // 64 KiB pages
    static constexpr uint64_t kPageBytes = uint64_t{1} << kPageShift;
    static constexpr uint32_t kCapacity = 1u << kLog2Capacity;

    // Maps `pages` pages from VA page `va >> 16` to CPU page `cpu >> 16` (both page-aligned);
    // an existing mapping of a page is replaced. False (nothing more mapped) when the table would
    // be more than 7/8 full.
    bool map(uint64_t va, uint64_t cpu, uint64_t pages) {
        if ((va | cpu) & (kPageBytes - 1))
            return false;
        for (uint64_t i = 0; i < pages; ++i)
            if (!put((va >> kPageShift) + i, (cpu >> kPageShift) + i))
                return false;
        return true;
    }

    void unmap(uint64_t va, uint64_t pages) {
        for (uint64_t i = 0; i < pages; ++i)
            erase((va >> kPageShift) + i);
    }

    // The CPU address that backs [va, va + bytes) when every page of it is mapped and the CPU
    // pages are consecutive; false otherwise.
    bool resolve(uint64_t va, uint64_t bytes, uint64_t* cpu) const {
        if (bytes == 0 || va > UINT64_MAX - bytes)
            return false;
        const uint64_t first = va >> kPageShift, last = (va + bytes - 1) >> kPageShift;
        uint64_t base = 0;
        if (!get(first, &base))
            return false;
        for (uint64_t p = first + 1; p <= last; ++p) {
            uint64_t page = 0;
            if (!get(p, &page) || page != base + (p - first))
                return false;
        }
        *cpu = (base << kPageShift) | (va & (kPageBytes - 1));
        return true;
    }

    // The longest prefix of [va, va + bytes) whose pages are mapped to consecutive CPU pages:
    // its CPU address and length (at most `bytes`). False when the first page is not mapped.
    // Walking a range run by run covers mappings whose pool pages are scattered (the title's
    // video planes: 8 MiB over pages that are not consecutive in its pool).
    bool run(uint64_t va, uint64_t bytes, uint64_t* cpu, uint64_t* run_bytes) const {
        if (bytes == 0 || va > UINT64_MAX - bytes)
            return false;
        const uint64_t first = va >> kPageShift, last = (va + bytes - 1) >> kPageShift;
        uint64_t base = 0;
        if (!get(first, &base))
            return false;
        uint64_t p = first + 1;
        for (; p <= last; ++p) {
            uint64_t page = 0;
            if (!get(p, &page) || page != base + (p - first))
                break;
        }
        const uint64_t end = p > last ? va + bytes : p << kPageShift;
        *cpu = (base << kPageShift) | (va & (kPageBytes - 1));
        *run_bytes = end - va;
        return true;
    }

    uint32_t size() const { return used_; }

private:
    struct Slot {
        uint64_t key; // VA page + 1; 0 = empty
        uint64_t value;
    };
    static constexpr uint32_t home(uint64_t key) {
        return static_cast<uint32_t>((key * 0x9e3779b97f4a7c15ull) >> (64 - kLog2Capacity));
    }
    bool put(uint64_t va_page, uint64_t cpu_page) {
        const uint64_t key = va_page + 1;
        for (uint32_t i = home(key);; i = (i + 1) & (kCapacity - 1)) {
            if (slots_[i].key == key) {
                slots_[i].value = cpu_page;
                return true;
            }
            if (slots_[i].key == 0) {
                if (used_ + 1 > kCapacity - kCapacity / 8)
                    return false;
                slots_[i] = {key, cpu_page};
                ++used_;
                return true;
            }
        }
    }
    bool get(uint64_t va_page, uint64_t* cpu_page) const {
        const uint64_t key = va_page + 1;
        for (uint32_t i = home(key);; i = (i + 1) & (kCapacity - 1)) {
            if (slots_[i].key == key) {
                *cpu_page = slots_[i].value;
                return true;
            }
            if (slots_[i].key == 0)
                return false;
        }
    }
    void erase(uint64_t va_page) {
        const uint64_t key = va_page + 1;
        uint32_t i = home(key);
        while (slots_[i].key != key) {
            if (slots_[i].key == 0)
                return;
            i = (i + 1) & (kCapacity - 1);
        }
        // Backward shift: move later entries of the probe run into the hole when their home
        // position does not lie (cyclically) between the hole and themselves.
        for (uint32_t j = (i + 1) & (kCapacity - 1);; j = (j + 1) & (kCapacity - 1)) {
            if (slots_[j].key == 0)
                break;
            const uint32_t h = home(slots_[j].key);
            const bool stays = i <= j ? (i < h && h <= j) : (i < h || h <= j);
            if (!stays) {
                slots_[i] = slots_[j];
                i = j;
            }
        }
        slots_[i] = {0, 0};
        --used_;
    }

    Slot slots_[kCapacity] = {};
    uint32_t used_ = 0;
};

} // namespace rt
