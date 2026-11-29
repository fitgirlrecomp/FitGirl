// The APU heap's bookkeeping (no Windows, no CRT): one contiguous range of host memory whose APU
// (audio processor) address is base + offset, and the blocks allocated from it, sorted by offset.
//
// Public contract (Xbox GDK reference, apu.h): ApuAlloc returns a virtual address and an APU
// physical address, two views of the same memory; the alignment (a power of two, at least 4)
// applies to the APU address; ApuFree invalidates both; ApuMapVirtualAddress /
// ApuMapApuAddress translate between them and give 0 / null for an address that ApuAlloc did not
// return; ApuIsVirtualAddressValid also checks the APU address's alignment.
//
// Here the host range is reserved once, so the translation is linear and the APU address of any
// byte of a live block is base + its offset. Addresses outside every live block translate to
// nothing. First fit; O(blocks) per allocation, which is what the title's audio set-up needs.
#pragma once

#include <stdint.h>

namespace acphal {

struct ApuBlock {
    uint32_t offset, size;
};

class ApuHeap {
public:
    // `blocks`: storage for up to `capacity` live blocks (the caller owns it). `apu_base` is the
    // APU address of offset 0 (non-zero: 0 means "no address" to titles).
    constexpr void init(uint32_t apu_base, uint32_t bytes, ApuBlock* blocks, uint32_t capacity) {
        base_ = apu_base;
        bytes_ = bytes;
        blocks_ = blocks;
        capacity_ = capacity;
        count_ = 0;
        used_ = 0;
    }
    constexpr bool ready() const { return blocks_ != nullptr; }
    constexpr uint32_t base() const { return base_; }
    constexpr uint32_t bytes() const { return bytes_; }
    constexpr uint32_t count() const { return count_; }
    constexpr uint64_t used() const { return used_; }

    // The offset of a new block of `size` bytes whose APU address is a multiple of `align`;
    // false when the arguments are invalid or no gap is large enough.
    constexpr bool alloc(uint32_t size, uint32_t align, uint32_t* offset) {
        if (!ready() || size == 0 || align < 4 || (align & (align - 1)) != 0 || count_ == capacity_)
            return false;
        uint64_t start = 0;
        for (uint32_t i = 0; i <= count_; ++i) {
            const uint64_t end = i < count_ ? blocks_[i].offset : bytes_;
            const uint64_t apu = base_ + start;
            const uint64_t at = ((apu + align - 1) & ~uint64_t{align - 1}) - base_;
            if (at + size <= end) {
                for (uint32_t k = count_; k > i; --k)
                    blocks_[k] = blocks_[k - 1];
                blocks_[i] = ApuBlock{static_cast<uint32_t>(at), size};
                ++count_;
                used_ += size;
                *offset = static_cast<uint32_t>(at);
                return true;
            }
            if (i < count_)
                start = uint64_t{blocks_[i].offset} + blocks_[i].size;
        }
        return false;
    }

    // Frees the block that starts at `offset`; false when no block starts there.
    constexpr bool free(uint32_t offset) {
        const int32_t i = find(offset);
        if (i < 0 || blocks_[i].offset != offset)
            return false;
        used_ -= blocks_[i].size;
        for (uint32_t k = static_cast<uint32_t>(i); k + 1 < count_; ++k)
            blocks_[k] = blocks_[k + 1];
        --count_;
        return true;
    }

    // True when `offset` lies inside a live block.
    constexpr bool live(uint64_t offset) const {
        if (offset >= bytes_)
            return false;
        const int32_t i = find(static_cast<uint32_t>(offset));
        return i >= 0 && offset < uint64_t{blocks_[i].offset} + blocks_[i].size;
    }

private:
    // Index of the last block whose offset is <= `offset`, or -1.
    constexpr int32_t find(uint32_t offset) const {
        int32_t lo = 0, hi = static_cast<int32_t>(count_) - 1, best = -1;
        while (lo <= hi) {
            const int32_t mid = lo + (hi - lo) / 2;
            if (blocks_[mid].offset <= offset) {
                best = mid;
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        return best;
    }

    uint32_t base_ = 0, bytes_ = 0;
    ApuBlock* blocks_ = nullptr;
    uint32_t capacity_ = 0, count_ = 0;
    uint64_t used_ = 0;
};

} // namespace acphal
