// Guest GPU virtual address -> Vulkan device address, page by page (ADR-0002 follow-up).
//
// On the console a GPU virtual address is the title's CPU address of the memory. Here guest
// memory reaches the GPU through imports (VK_EXT_external_memory_host), each with its own device
// address, so addresses are translated through this two-level table of 64 KiB pages over a
// 40-bit guest VA space: level 1 has 1024 entries of 1 GiB, each the device address of a level-2
// page of 16384 entries; a level-2 entry is the device address of the guest page. The CPU uses it
// for root descriptors; shaders read the same memory for raw addresses (dxil-spirv patch, xbox va
// table SpecId), with no bounds checks.
//
// Unmapped addresses never lead the GPU to address 0: absent level-1 entries point at a shared
// "null" level-2 page whose entries all point at a zeroed dummy page (64 KiB + 64 bytes, so the
// widest access, 16 bytes at any page offset, stays inside). A shader using an address that was
// never imported (or released) reads zeros or writes into the dummy page instead of faulting the
// device; dummy_device() lets callers inspect it. The CPU view (translate) reports 0.
//
// Storage layout (caller-provided, host-visible, of storage_bytes(l2_pages)):
//   [level 1][null level 2][level-2 pages ...][dummy page]
//
// Pure and freestanding (<stdint.h> only), unit-tested natively (tests/test_va_table.cpp).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace rt {

class VaTable {
public:
    static constexpr uint64_t kPage = 64 << 10;
    static constexpr uint32_t kL1 = 1024;  // 1 GiB each
    static constexpr uint32_t kL2 = 16384; // 64 KiB each
    static constexpr uint64_t kVaLimit = uint64_t{1} << 40;
    static constexpr uint64_t kL1Bytes = kL1 * 8;
    static constexpr uint64_t kL2Bytes = kL2 * 8;
    static constexpr uint64_t kDummyBytes = kPage + 64;
    static constexpr uint64_t storage_bytes(uint32_t l2_pages) {
        return kL1Bytes + (uint64_t{l2_pages} + 1) * kL2Bytes + kDummyBytes;
    }

    // `host` and `device` address the same storage of storage_bytes(l2_pages) (any contents:
    // init writes all of it that is read).
    void init(void* host, uint64_t device, uint32_t l2_pages) {
        host_ = static_cast<uint8_t*>(host);
        device_ = device;
        l2_pages_ = l2_pages;
        used_ = 0;
        null_l2_ = device + kL1Bytes;
        dummy_ = device + kL1Bytes + (uint64_t{l2_pages} + 1) * kL2Bytes;
        uint8_t* d = host_ + (dummy_ - device_);
        for (uint64_t k = 0; k < kDummyBytes; ++k)
            d[k] = 0;
        fill(null_l2_);
        for (uint32_t k = 0; k < kL1; ++k)
            l1()[k] = null_l2_;
    }
    uint64_t device_address() const { return device_; } // of level 1: the shader's table
    uint64_t dummy_device() const { return dummy_; }    // where unmapped accesses land
    uint8_t* dummy_host() const { return host_ == nullptr ? nullptr : host_ + (dummy_ - device_); }
    uint32_t l2_pages_used() const { return used_; }

    // Maps [va, va + bytes) (64 KiB aligned) to [device, device + bytes). `device` needs only dword
    // alignment: entries hold the device address of each guest page, whatever its alignment
    // (measured: imports under Proton 10 + NVIDIA get 8 KiB-aligned device addresses). Fails
    // (false, nothing changed) when out of range or out of level-2 pages.
    bool map(uint64_t va, uint64_t bytes, uint64_t device) {
        if (!aligned(va) || !aligned(bytes) || device == 0 || (device & 3) != 0 || bytes == 0 ||
            va >= kVaLimit || bytes > kVaLimit - va || device > UINT64_MAX - bytes)
            return false;
        // Reserve every level-2 page first, so a failure leaves the table unchanged.
        uint32_t needed = 0;
        for (uint64_t g = va >> 30; g <= (va + bytes - 1) >> 30; ++g)
            needed += l1()[g] == null_l2_ ? 1 : 0;
        if (needed > l2_pages_ - used_)
            return false;
        for (uint64_t p = 0; p < bytes; p += kPage)
            *entry(va + p, true) = device + p;
        return true;
    }

    // Unmaps [va, va + bytes) (64 KiB aligned). Level-2 pages are kept for reuse.
    void unmap(uint64_t va, uint64_t bytes) {
        if (!aligned(va) || !aligned(bytes) || va >= kVaLimit || bytes > kVaLimit - va)
            return;
        for (uint64_t p = 0; p < bytes; p += kPage)
            if (uint64_t* e = entry(va + p, false))
                *e = dummy_;
    }

    // Unmaps the pages of [va, va + bytes) that still point into [device, device + bytes): pages
    // another import has mapped since stay (overlapping imports of the same guest memory).
    void unmap_if(uint64_t va, uint64_t bytes, uint64_t device) {
        if (!aligned(va) || !aligned(bytes) || va >= kVaLimit || bytes > kVaLimit - va)
            return;
        for (uint64_t p = 0; p < bytes; p += kPage)
            if (uint64_t* e = entry(va + p, false); e != nullptr && *e == device + p)
                *e = dummy_;
    }

    // Device address of guest `va`, or 0 when unmapped.
    uint64_t translate(uint64_t va) const {
        if (va >= kVaLimit)
            return 0;
        const uint64_t* e = const_cast<VaTable*>(this)->entry(va & ~(kPage - 1), false);
        return e == nullptr || *e == dummy_ ? 0 : *e + (va & (kPage - 1));
    }

    // True when [va, va + bytes) is mapped to one contiguous device range (so a root descriptor
    // can point at it with a single device address).
    bool contiguous(uint64_t va, uint64_t bytes) const {
        if (!bytes || va >= kVaLimit || bytes > kVaLimit - va)
            return false;
        const uint64_t first = translate(va);
        if (!first)
            return false;
        for (uint64_t p = (va & ~(kPage - 1)) + kPage; p < va + bytes; p += kPage)
            if (translate(p) != first + (p - va))
                return false;
        return true;
    }

private:
    static constexpr bool aligned(uint64_t v) { return (v & (kPage - 1)) == 0; }
    uint64_t* l1() { return reinterpret_cast<uint64_t*>(host_); }
    void fill(uint64_t l2_device) {
        auto* l2 = reinterpret_cast<uint64_t*>(host_ + (l2_device - device_));
        for (uint32_t k = 0; k < kL2; ++k)
            l2[k] = dummy_;
    }

    // Level-2 entry of the page at `va`; with `create`, allocates the level-2 page (map() has
    // checked that enough are left). Never returns an entry of the shared null page.
    uint64_t* entry(uint64_t va, bool create) {
        if (host_ == nullptr)
            return nullptr;
        uint64_t& l1e = l1()[va >> 30];
        if (l1e == null_l2_) {
            if (!create || used_ == l2_pages_)
                return nullptr;
            l1e = device_ + kL1Bytes + (uint64_t{used_} + 1) * kL2Bytes;
            fill(l1e);
            ++used_;
        }
        auto* l2 = reinterpret_cast<uint64_t*>(host_ + (l1e - device_));
        return &l2[(va >> 16) & (kL2 - 1)];
    }

    uint8_t* host_ = nullptr;
    uint64_t device_ = 0, null_l2_ = 0, dummy_ = 0;
    uint32_t l2_pages_ = 0, used_ = 0;
};

} // namespace rt
