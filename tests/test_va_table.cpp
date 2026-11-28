// rt/va_table.hpp: guest GPU VA -> device address page table (shared by d3d12_xs and shaders).
#include <doctest/doctest.h>

#include <cstring>
#include <rt/va_table.hpp>
#include <vector>

namespace {
constexpr uint64_t K = rt::VaTable::kPage;
constexpr uint64_t kDev = 0x7000000000ull; // fake device address of the storage
struct Table {
    std::vector<uint64_t> storage;
    rt::VaTable t;
    explicit Table(uint32_t l2) : storage(rt::VaTable::storage_bytes(l2) / 8, 0) {
        t.init(storage.data(), kDev, l2);
    }
    // The shader's view: read through device addresses (offsets into the same storage).
    uint64_t gpu_read(uint64_t device) const { return storage[(device - kDev) / 8]; }
    uint64_t gpu_translate(uint64_t va) const { // the lookup the dxil-spirv patch emits
        const uint64_t l2 = gpu_read(t.device_address() + (va >> 30) * 8);
        const uint64_t page = gpu_read(l2 + ((va >> 16) & 0x3fff) * 8);
        return page + (va & 0xffff);
    }
};
} // namespace

TEST_CASE("va table: map, translate and unmap pages") {
    Table x(4);
    CHECK(x.t.map(0x3790000, 3 * K, 0x900000000ull));
    CHECK(x.t.translate(0x3790000) == 0x900000000ull);
    CHECK(x.t.translate(0x3790000 + 2 * K + 0x1234) == 0x900000000ull + 2 * K + 0x1234);
    CHECK(x.t.translate(0x3790000 + 3 * K) == 0);
    CHECK(x.t.translate(0x3780000) == 0);
    CHECK(x.gpu_translate(0x3790000 + K + 8) == 0x900000000ull + K + 8);
    x.t.unmap(0x3790000 + K, K);
    CHECK(x.t.translate(0x3790000 + K) == 0);
    CHECK(x.t.translate(0x3790000 + 2 * K) == 0x900000000ull + 2 * K);
}

TEST_CASE("va table: ranges across 1 GiB level-1 boundaries; shader view agrees") {
    Table x(4);
    const uint64_t va = (uint64_t{5} << 30) - K; // last page of GiB 4, first of GiB 5
    CHECK(x.t.map(va, 2 * K, 0x200000000ull));
    CHECK(x.t.l2_pages_used() == 2);
    CHECK(x.t.translate(va + K + 4) == 0x200000000ull + K + 4);
    CHECK(x.gpu_translate(va + K + 4) == x.t.translate(va + K + 4));
    CHECK(x.gpu_translate(va + 16) == 0x200000000ull + 16);
}

TEST_CASE("va table: failures change nothing") {
    Table x(1);
    CHECK_FALSE(x.t.map(0x1000, K, 0x100000000ull)); // unaligned VA
    CHECK_FALSE(x.t.map(0, K, 0x100001002ull));      // device address not dword aligned
    CHECK_FALSE(x.t.map(0, K, 0));                   // device address 0 (= unmapped)
    CHECK_FALSE(x.t.map(rt::VaTable::kVaLimit, K, 0x100000000ull));       // out of range
    CHECK_FALSE(x.t.map((uint64_t{1} << 30) - K, 2 * K, 0x100000000ull)); // needs 2 level-2 pages
    CHECK(x.t.l2_pages_used() == 0);
    CHECK(x.t.translate((uint64_t{1} << 30) - K) == 0);
}

TEST_CASE("va table: contiguity for root descriptors") {
    Table x(2);
    CHECK(x.t.map(0x10000000, 2 * K, 0x500000000ull));
    CHECK(x.t.map(0x10000000 + 2 * K, K, 0x600000000ull)); // adjacent VA, another import
    CHECK(x.t.contiguous(0x10000000 + 100, 2 * K - 100));
    CHECK_FALSE(x.t.contiguous(0x10000000 + 100, 2 * K)); // crosses into the other import
    CHECK_FALSE(x.t.contiguous(0x20000000, 4));           // unmapped
}

TEST_CASE("va table: unmap_if keeps pages that another import mapped since") {
    Table x(1);
    CHECK(x.t.map(0x40000000 - 0x40000000 + 4 * K, 2 * K, 0x800000000ull)); // import A: pages 4-5
    CHECK(x.t.map(5 * K, 2 * K, 0x900000000ull));                           // import B: pages 5-6
    x.t.unmap_if(4 * K, 2 * K, 0x800000000ull);                             // release A
    CHECK(x.t.translate(4 * K) == 0);
    CHECK(x.t.translate(5 * K) == 0x900000000ull); // B's page survives
    CHECK(x.t.translate(6 * K) == 0x900000000ull + K);
}

// Regression (2026-11-28): imports get 8 KiB-aligned device addresses, which map() refused while
// it required 64 KiB alignment, so no import entered the table.
TEST_CASE("va table: device addresses need not be page aligned") {
    Table x(2);
    const uint64_t dev = 0x6e82000; // observed import device address
    CHECK(x.t.map(0x1140000, 2 * K, dev));
    CHECK(x.t.translate(0x1140000) == dev);
    CHECK(x.t.translate(0x1140000 + K + 0x10) == dev + K + 0x10);
    CHECK(x.gpu_translate(0x1140000 + K - 4) == dev + K - 4);
    CHECK(x.t.contiguous(0x1140000 + 8, 2 * K - 8));
}

// Unmapped (never mapped, unmapped, released) addresses lead the shader's lookup to the dummy
// page, never to address 0; the CPU view reports 0.
TEST_CASE("va table: unmapped addresses reach the dummy page on the GPU") {
    Table x(2);
    const uint64_t dummy = x.t.dummy_device();
    CHECK(x.t.translate(0x5550000) == 0);
    CHECK(x.gpu_translate(0x5550000 + 0x1238) == dummy + 0x1238);       // absent level 1
    CHECK(x.gpu_translate(0xffffff0000ull + 0xfff0) == dummy + 0xfff0); // last page, +16 fits
    CHECK(x.t.map(0x5550000, K, 0x900000000ull));
    CHECK(x.gpu_translate(0x5560000 + 4) == dummy + 4); // same level 2, absent
    x.t.unmap(0x5550000, K);
    CHECK(x.t.translate(0x5550000) == 0);
    CHECK(x.gpu_translate(0x5550000 + 8) == dummy + 8); // unmapped
    CHECK(x.t.map(0x5550000, K, 0x900000000ull));
    x.t.unmap_if(0x5550000, K, 0x900000000ull);
    CHECK(x.gpu_translate(0x5550000) == dummy); // released
    CHECK(x.t.dummy_host()[0] == 0);
    CHECK(x.t.dummy_device() + rt::VaTable::kDummyBytes == kDev + rt::VaTable::storage_bytes(2));
}

TEST_CASE("va table: range arithmetic cannot wrap or escape the guest limit") {
    Table x(2);
    CHECK(x.t.map(0x10000000, K, 0x500000000ull));
    CHECK_FALSE(x.t.contiguous(0x10000000, 0));
    CHECK_FALSE(x.t.contiguous(0x10000000, UINT64_MAX));
    CHECK_FALSE(x.t.contiguous(UINT64_MAX - 3, 8));
    CHECK_FALSE(x.t.map(0x20000000, K, UINT64_MAX - K + 1));
    CHECK(x.t.translate(0x10000000) == 0x500000000ull);
    CHECK(x.t.translate(0x20000000) == 0);
}
