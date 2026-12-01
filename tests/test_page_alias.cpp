// rt/page_alias.hpp: GPU-only page mappings (d3d12_xs queue slot 31) resolved to the CPU view of
// the title's physical page pool.
#include <doctest/doctest.h>
#include <map>
#include <memory>
#include <rt/page_alias.hpp>

namespace {
constexpr uint64_t kPage = 0x10000;
}

TEST_CASE("page alias: consecutive pool pages resolve, anything else does not") {
    auto t = std::make_unique<rt::PageAliasTable<10>>();
    const uint64_t va = 0xba3070000, pool = 0xe43200000;
    // 512 pages mapped from pool page 0x100: a 3840x2160 RGBA8 texture (0x1fa4000 bytes) fits.
    REQUIRE(t->map(va, pool + 0x100 * kPage, 512));
    uint64_t cpu = 0;
    CHECK(t->resolve(va + 0x1234, 0x1fa4000, &cpu));
    CHECK(cpu == pool + 0x100 * kPage + 0x1234);
    // Past the mapped pages, or before them: not resolved.
    CHECK_FALSE(t->resolve(va + 511 * kPage, 2 * kPage, &cpu));
    CHECK_FALSE(t->resolve(va - 1, 2, &cpu));
    CHECK_FALSE(t->resolve(va, 0, &cpu));
    // A page remapped elsewhere breaks the run (not consecutive in the pool).
    REQUIRE(t->map(va + 10 * kPage, pool + 0x5000 * kPage, 1));
    CHECK_FALSE(t->resolve(va, 20 * kPage, &cpu));
    CHECK(t->resolve(va + 10 * kPage + 8, 4, &cpu));
    CHECK(cpu == pool + 0x5000 * kPage + 8);
    // Unmapped pages are gone; the rest stays.
    t->unmap(va + 100 * kPage, 2);
    CHECK_FALSE(t->resolve(va + 100 * kPage, 1, &cpu));
    CHECK(t->resolve(va + 102 * kPage, kPage, &cpu));
    CHECK(t->size() == 510);
    // Unaligned mappings are refused.
    CHECK_FALSE(t->map(va + 1, pool, 1));
}

TEST_CASE("page alias: random maps and unmaps agree with a reference map (collisions, deletion)") {
    auto t = std::make_unique<rt::PageAliasTable<8>>(); // 256 slots, at most 224 used
    std::map<uint64_t, uint64_t> ref;
    uint64_t seed = 1;
    auto rnd = [&] { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return seed >> 33; };
    for (int step = 0; step < 20000; ++step) {
        const uint64_t page = rnd() % 400, n = 1 + rnd() % 4;
        if (rnd() % 2 && ref.size() + n < 200) {
            const uint64_t cpu = rnd() % 1000;
            REQUIRE(t->map(page * kPage, cpu * kPage, n));
            for (uint64_t i = 0; i < n; ++i)
                ref[page + i] = cpu + i;
        } else {
            t->unmap(page * kPage, n);
            for (uint64_t i = 0; i < n; ++i)
                ref.erase(page + i);
        }
        REQUIRE(t->size() == ref.size());
    }
    int checked = 0;
    for (uint64_t page = 0; page < 410; ++page) {
        uint64_t cpu = 0;
        const auto it = ref.find(page);
        const bool found = t->resolve(page * kPage + 3, 1, &cpu);
        CHECK(found == (it != ref.end()));
        if (found && it != ref.end())
            CHECK(cpu == it->second * kPage + 3);
        ++checked;
    }
    CHECK(checked == 410);
}

TEST_CASE("page alias: a full table refuses more pages") {
    auto t = std::make_unique<rt::PageAliasTable<4>>(); // 16 slots, at most 14 used
    CHECK(t->map(0, 0, 14));
    CHECK_FALSE(t->map(100 * kPage, 0, 1));
    t->unmap(0, 1);
    CHECK(t->map(100 * kPage, 0, 1));
}

TEST_CASE("page alias: runs over scattered pool pages") {
    static rt::PageAliasTable<8> t;
    constexpr uint64_t P = 0x10000, va = 0xb98070000ull, pool = 0xe43200000ull;
    // Pages 0, 1 -> pool 10, 11 (consecutive); page 2 -> pool 40; page 3 unmapped.
    CHECK(t.map(va, pool + 10 * P, 2));
    CHECK(t.map(va + 2 * P, pool + 40 * P, 1));
    uint64_t cpu = 0, n = 0;
    CHECK(t.run(va + 0x100, 3 * P - 0x200, &cpu, &n));
    CHECK(cpu == pool + 10 * P + 0x100);
    CHECK(n == 2 * P - 0x100); // up to the end of page 1
    CHECK(t.run(va + 2 * P, 0x80, &cpu, &n));
    CHECK(cpu == pool + 40 * P);
    CHECK(n == 0x80); // never past the range asked for
    // The whole range is not one run, so resolve() refuses it; run() still walks it.
    CHECK_FALSE(t.resolve(va, 3 * P, &cpu));
    // Negative controls: an unmapped first page; an empty range.
    CHECK_FALSE(t.run(va + 3 * P, 0x10, &cpu, &n));
    CHECK_FALSE(t.run(va, 0, &cpu, &n));
}
