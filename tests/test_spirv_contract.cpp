#include <doctest/doctest.h>

#include <rt/spirv_stage.hpp>
#include <vector>
TEST_CASE("SPIRV entry contract rejects malformed instructions and mismatched stages") {
    // Structural entry record only. This deliberately does not claim full SPIR-V validity.
    std::vector<uint32_t> words = {0x07230203,      0x00010300, 0, 2,          0,
                                   (5u << 16) | 15, 0,          1, 0x6e69616d, 0};
    CHECK(rt::spirv_entry_stage(words.data(), words.size() * 4, "main", 1));
    CHECK_FALSE(rt::spirv_entry_stage(words.data(), words.size() * 4, "other", 1));
    CHECK_FALSE(rt::spirv_entry_stage(words.data(), words.size() * 4, "main", 16));
    CHECK_FALSE(rt::spirv_entry_stage(words.data(), words.size() * 4 - 1, "main", 1));
    auto bad = words;
    bad[5] = 15;
    CHECK_FALSE(rt::spirv_entry_stage(bad.data(), bad.size() * 4, "main", 1));
    bad = words;
    bad[9] = 0x7fffffff;
    CHECK_FALSE(rt::spirv_entry_stage(bad.data(), bad.size() * 4, "main", 1));
    bad = words;
    bad.insert(bad.end(), words.begin() + 5, words.end());
    CHECK_FALSE(rt::spirv_entry_stage(bad.data(), bad.size() * 4, "main", 1));
}
