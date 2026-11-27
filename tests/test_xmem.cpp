#include <doctest/doctest.h>

#include <cstdint>
#include <memory>
#include <vector>
#include <xmem/page_table.hpp>
#include <xmem/translate.hpp>
#include <xmem/view_table.hpp>

namespace {

constexpr uint64_t bit40 = uint64_t{1} << 40;

} // namespace

TEST_CASE("xmem translate: the game's first call becomes a 64K placeholder below 2^40") {
    // boot-20261127T024524Z-args1: rcx=0 rdx=0x600000000 r8=0x20402000 r9=0x21.
    const auto r = xmem::translate(true, 0x20402000, 0x21, 0x04);
    CHECK(r.action == xmem::Action::kAllocate);
    CHECK(r.pages == xmem::PageClass::k64K);
    CHECK(r.placeholder);
    CHECK(r.constrained);
    CHECK(r.host_kind == (xmem::kMemReserve | xmem::kMemReservePlaceholder));
    CHECK(r.host_protect == xmem::kPageNoAccess);
    CHECK(r.lowest == 4 * xmem::kGiB);
    CHECK(r.highest == bit40 - 1);
    CHECK(r.alignment == 0);
    CHECK(r.unknown_flags == 0x20); // bit 5: meaning unknown, logged
}

TEST_CASE("xmem translate: console bits never reach the host") {
    for (uint32_t kind : {0x20402000u, 0x20003000u, 0x20403000u, 0x00003000u}) {
        const auto r = xmem::translate(true, kind, 0x3, 0x04 | 0x400 | 0x800);
        CAPTURE(kind);
        CHECK((r.host_kind & xmem::kKindPages64K) == 0);
        CHECK((r.host_protect & ~xmem::kHostProtectionMask) == 0);
    }
}

TEST_CASE("xmem translate: 2 MiB pages ask for 2 MiB alignment only at a host-chosen address") {
    const auto free = xmem::translate(true, 0x20003000, 0x3, 0x04);
    CHECK(free.pages == xmem::PageClass::k2M);
    CHECK(free.alignment == xmem::k2MiB);
    CHECK(free.host_kind == 0x3000);
    CHECK(free.host_protect == 0x04);
    const auto fixed = xmem::translate(false, 0x20001000, 0x3, 0x04);
    CHECK_FALSE(fixed.constrained);
    CHECK(fixed.host_kind == 0x1000);
}

TEST_CASE("xmem translate: 64K pages with a commit are ordinary committed memory") {
    const auto r = xmem::translate(true, 0x20403000, 0x3, 0x04);
    CHECK_FALSE(r.placeholder);
    CHECK(r.host_kind == 0x3000);
    CHECK(r.host_protect == 0x04);
}

TEST_CASE("xmem translate: replacing part of a placeholder keeps it a placeholder") {
    const auto r = xmem::translate(false, 0x20402000 | xmem::kMemReplacePlaceholder, 0x3, 0x04);
    CHECK(r.action == xmem::Action::kKeepPlaceholder);
}

TEST_CASE("xmem translate: address windows from flags") {
    uint64_t lo = 1, hi = 1;
    xmem::address_window(0x4, lo, hi);
    CHECK(lo == 0);
    CHECK(hi == 0xffffffffull);
    xmem::address_window(0x0, lo, hi);
    CHECK(lo == 4 * xmem::kGiB);
    CHECK(hi == bit40 - 1);
    xmem::address_window(uint64_t{1} << 12, lo, hi);
    CHECK(hi == (uint64_t{1} << 46) - 1);
    xmem::address_window(uint64_t{7} << 12, lo, hi);
    CHECK(hi == bit40 - 1);
    // The 32-bit bit wins over the field.
    xmem::address_window(0x4 | (uint64_t{3} << 12), lo, hi);
    CHECK(hi == 0xffffffffull);
}

TEST_CASE("xmem translate: no protection becomes PAGE_NOACCESS") {
    CHECK(xmem::translate(false, 0x1000, 0x3, 0).host_protect == xmem::kPageNoAccess);
    CHECK(xmem::translate(false, 0x1000, 0x3, 0x800).host_protect == xmem::kPageNoAccess);
}

TEST_CASE("xmem page table: numbers, lookup and release") {
    auto table = std::make_unique<xmem::PageTable<4>>();
    std::vector<uint64_t> bits_a(xmem::bitmap_words(70)), bits_b(xmem::bitmap_words(3));
    const uint64_t a = table->add(70, 0xa0, bits_a.data());
    const uint64_t b = table->add(3, 0xb0, bits_b.data());
    REQUIRE(a == xmem::kFirstPageNumber);
    REQUIRE(b == a + 70 * xmem::kFramesPerPage);

    uintptr_t section = 0;
    uint64_t index = 0;
    REQUIRE(table->lookup(a + 69 * 16, section, index));
    CHECK(section == 0xa0);
    CHECK(index == 69);
    REQUIRE(table->lookup(b + 2 * 16, section, index));
    CHECK(section == 0xb0);
    CHECK(index == 2);
    CHECK_FALSE(table->lookup(0, section, index));
    CHECK_FALSE(table->lookup(a + 1, section, index));      // not a multiple of 16
    CHECK_FALSE(table->lookup(b + 3 * 16, section, index)); // past the last allocation

    auto r = table->release(a);
    CHECK(r.known);
    CHECK(r.close_section == 0);
    CHECK_FALSE(table->lookup(a, section, index));
    CHECK_FALSE(table->release(a).known); // double free
    for (uint64_t i = 1; i < 70; ++i) {
        r = table->release(a + i * 16);
        CHECK(r.known);
    }
    CHECK(r.close_section == 0xa0);
    CHECK(r.free_bits == bits_a.data());
    CHECK(table->allocations() == 1);
    REQUIRE(table->lookup(b, section, index)); // the other allocation survives the removal
    CHECK(section == 0xb0);
}

TEST_CASE("xmem page table: capacity and number limits") {
    auto table = std::make_unique<xmem::PageTable<1>>();
    std::vector<uint64_t> bits(xmem::bitmap_words(1));
    CHECK(table->add(0, 1, bits.data()) == 0);
    CHECK(table->add(1, 1, nullptr) == 0);
    REQUIRE(table->add(1, 1, bits.data()) != 0);
    CHECK(table->add(1, 2, bits.data()) == 0); // table full

    auto big = std::make_unique<xmem::PageTable<2>>();
    const uint64_t max_pages = (xmem::kPageNumberLimit - xmem::kFirstPageNumber) / 16;
    std::vector<uint64_t> huge(xmem::bitmap_words(max_pages));
    CHECK(big->add(max_pages + 1, 1, huge.data()) == 0); // would pass 2^25
    CHECK(big->add(max_pages, 1, huge.data()) != 0);
}

TEST_CASE("xmem view table: insert, find, erase, reuse and duplicates") {
    std::vector<xmem::View> storage(16);
    xmem::ViewTable t;
    t.init(storage.data(), storage.size());
    const uint64_t k = 64 << 10;
    CHECK(t.insert({5 * k, 7, 100, 3}));
    CHECK_FALSE(t.insert({5 * k, 8, 1, 1})); // same base
    CHECK_FALSE(t.insert({0, 1, 1, 1}));     // base 0 is "empty"
    xmem::View v;
    REQUIRE(t.find(5 * k, v));
    CHECK(v.section == 7);
    CHECK(v.index == 100);
    CHECK(v.pages == 3);
    CHECK_FALSE(t.find(6 * k, v));
    CHECK(t.erase(5 * k));
    CHECK_FALSE(t.find(5 * k, v));
    CHECK_FALSE(t.erase(5 * k));
    CHECK(t.size() == 0);
}

TEST_CASE("xmem view table: colliding keys stay findable across tombstones; load limit") {
    std::vector<xmem::View> storage(16);
    xmem::ViewTable t;
    t.init(storage.data(), storage.size());
    const uint64_t k = 64 << 10;
    for (uint64_t i = 1; i <= 12; ++i) // 75% of 16
        CHECK(t.insert({i * k, i, i, 1}));
    CHECK_FALSE(t.insert({13 * k, 13, 13, 1})); // over the load limit
    for (uint64_t i = 1; i <= 12; i += 2)
        CHECK(t.erase(i * k));
    xmem::View v;
    for (uint64_t i = 2; i <= 12; i += 2) {
        REQUIRE(t.find(i * k, v));
        CHECK(v.section == i);
    }
    for (uint64_t i = 2; i <= 12; i += 2) // present keys are still rejected after tombstones
        CHECK_FALSE(t.insert({i * k, 99, 99, 1}));
    for (uint64_t i = 1; i <= 12; i += 2) // tombstones are reused
        CHECK(t.insert({i * k, i, i, 1}));
    CHECK(t.size() == 12);
}
