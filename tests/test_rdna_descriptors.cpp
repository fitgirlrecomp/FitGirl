// rt::encode_texture_srv (the T# a shader-resource view leaves in the descriptor heap) against the
// frontend's decoder, shader::rdna::describe_texture: what one writes, the other must read back.
#include <cstdint>
#include <doctest/doctest.h>

#include <rt/rdna_descriptors.hpp>

#include "../libs/shader/src/rdna/resource.hpp"

using namespace shader::rdna;

namespace {
TextureView decode(const uint32_t* t) {
    auto v = describe_texture(std::span<const uint32_t, 8>(t, 8));
    REQUIRE_MESSAGE(v.has_value(), (v ? "" : v.error()));
    return *v;
}
} // namespace

TEST_CASE("rdna T#: a Texture2D view encodes as the decoder reads it") {
    rt::TextureSrv s{0x12345678900ull, 28, 3840, 2160, 1, 1, false, 0x1688};
    uint32_t t[8] = {};
    REQUIRE(rt::encode_texture_srv(s, t));
    // The words the fixtures' hand-built T# has for the same view (rdna_draw_test.c t_sharp).
    const uint64_t a = s.address >> 8;
    CHECK(t[0] == static_cast<uint32_t>(a));
    CHECK(t[1] == (static_cast<uint32_t>((a >> 32) & 0xff) | (56u << 20) | (((3840u - 1) & 3) << 30)));
    CHECK(t[2] == (((3840u - 1) >> 2) | ((2160u - 1) << 14) | (1u << 31)));
    CHECK(t[3] == ((4u | (5u << 3) | (6u << 6) | (7u << 9)) | (9u << 28)));
    CHECK((t[4] | t[5] | t[6] | t[7]) == 0);
    const TextureView v = decode(t);
    CHECK(v.address == s.address);
    CHECK(v.format == vkenum::kFormatR8G8B8A8Unorm);
    CHECK(v.width == 3840);
    CHECK(v.height == 2160);
    CHECK(v.levels == 1);
    CHECK_FALSE(v.arrayed);
    CHECK(v.swizzle[0] == vkenum::kSwizzleR);
    CHECK(v.swizzle[1] == vkenum::kSwizzleR + 1);
    CHECK(v.swizzle[2] == vkenum::kSwizzleR + 2);
    CHECK(v.swizzle[3] == vkenum::kSwizzleR + 3);
}

TEST_CASE("rdna T#: channel order, component mapping, mips and arrays") {
    uint32_t t[8] = {};
    SUBCASE("B8G8R8A8: red reads the third byte") {
        REQUIRE(rt::encode_texture_srv({0x100000, 87, 64, 32, 1, 1, false, 0x1688}, t));
        const TextureView v = decode(t);
        CHECK(v.format == vkenum::kFormatR8G8B8A8Unorm);
        CHECK(v.swizzle[0] == vkenum::kSwizzleR + 2);
        CHECK(v.swizzle[2] == vkenum::kSwizzleR);
    }
    SUBCASE("mapping (A, forced 0, forced 1, R)") {
        const uint32_t mapping = 3u | (4u << 3) | (5u << 6) | (0u << 9) | (1u << 12);
        REQUIRE(rt::encode_texture_srv({0x100000, 28, 64, 32, 1, 1, false, mapping}, t));
        const TextureView v = decode(t);
        CHECK(v.swizzle[0] == vkenum::kSwizzleR + 3);
        CHECK(v.swizzle[1] == vkenum::kSwizzleZero);
        CHECK(v.swizzle[2] == vkenum::kSwizzleOne);
        CHECK(v.swizzle[3] == vkenum::kSwizzleR);
    }
    SUBCASE("R8_UNORM and R32_FLOAT read (R, 0, 0, 1)") {
        REQUIRE(rt::encode_texture_srv({0x100000, 61, 64, 32, 1, 1, false, 0x1688}, t));
        TextureView v = decode(t);
        CHECK(v.format == vkenum::kFormatR8Unorm);
        CHECK(v.swizzle[1] == vkenum::kSwizzleZero);
        CHECK(v.swizzle[3] == vkenum::kSwizzleOne);
        REQUIRE(rt::encode_texture_srv({0x100000, 41, 64, 32, 1, 1, false, 0x1688}, t));
        v = decode(t);
        CHECK(v.format == vkenum::kFormatR32Sfloat);
    }
    SUBCASE("mip levels") {
        REQUIRE(rt::encode_texture_srv({0x100000, 2, 64, 32, 7, 1, false, 0x1688}, t));
        const TextureView v = decode(t);
        CHECK(v.format == vkenum::kFormatR32G32B32A32Sfloat);
        CHECK(v.levels == 7);
    }
    SUBCASE("2D array") {
        REQUIRE(rt::encode_texture_srv({0x100000, 28, 64, 32, 1, 6, true, 0x1688}, t));
        const TextureView v = decode(t);
        CHECK(v.arrayed);
        CHECK(v.layers == 6);
    }
}

TEST_CASE("rdna T#: views outside the subset are refused and leave the words alone") {
    uint32_t t[8] = {7, 7, 7, 7, 7, 7, 7, 7};
    CHECK_FALSE(rt::encode_texture_srv({0x100010, 28, 64, 32, 1, 1, false, 0x1688}, t)); // unaligned
    CHECK_FALSE(rt::encode_texture_srv({0x100000, 29, 64, 32, 1, 1, false, 0x1688}, t)); // sRGB
    CHECK_FALSE(rt::encode_texture_srv({0x100000, 71, 64, 32, 1, 1, false, 0x1688}, t)); // BC1
    CHECK_FALSE(rt::encode_texture_srv({0x100000, 28, 64, 32, 1, 1, false, 6u | (1u << 12)}, t));
    CHECK_FALSE(rt::encode_texture_srv({0x100000, 28, 64, 32, 1, 2, false, 0x1688}, t)); // layers
    CHECK_FALSE(rt::encode_texture_srv({0x100000, 28, 64, 32, 17, 1, false, 0x1688}, t)); // levels
    for (uint32_t w : t)
        CHECK(w == 7);
}

TEST_CASE("rdna V#: structured, raw and typed buffer views") {
    uint32_t d[4] = {9, 9, 9, 9};
    SUBCASE("structured float4x4 (stride 64) from element 2") {
        REQUIRE(rt::encode_buffer_view({0x10004ea0000ull, 2, 30, 64, 0, false}, d));
        const uint64_t base = d[0] | (uint64_t{d[1] & 0xffff} << 32); // as rdna_draw.cpp reads it
        CHECK(base == 0x10004ea0000ull + 2 * 64);
        CHECK(((d[1] >> 16) & 0x3fff) == 64);
        CHECK(d[2] == 30);
        CHECK(d[3] == rt::kTitleVsharpWord3);
    }
    SUBCASE("raw: stride 0, records in bytes") {
        REQUIRE(rt::encode_buffer_view({0x200000, 4, 16, 0, 39, true}, d));
        CHECK(d[0] == 0x200000 + 16);
        CHECK(((d[1] >> 16) & 0x3fff) == 0);
        CHECK(d[2] == 64);
    }
    SUBCASE("typed R32_UINT: stride 4, records in elements") {
        REQUIRE(rt::encode_buffer_view({0x200000, 2, 16, 0, 42, false}, d));
        CHECK(d[0] == 0x200000 + 8);
        CHECK(((d[1] >> 16) & 0x3fff) == 4);
        CHECK(d[2] == 16);
    }
    SUBCASE("refused") {
        CHECK_FALSE(rt::encode_buffer_view({0x200000, 0, 16, 0, 71, false}, d));   // typed BC1
        CHECK_FALSE(rt::encode_buffer_view({0x200000, 0, 16, 0, 40, false}, d));   // typed D32
        CHECK_FALSE(rt::encode_buffer_view({0x200000, 0, 16, 0x4000, 0, false}, d)); // stride too big
        CHECK_FALSE(rt::encode_buffer_view({0x200000, 0, 0, 16, 0, false}, d));     // empty
        CHECK_FALSE(rt::encode_buffer_view({0x200000, 0, 16, 4, 39, true}, d));     // raw with stride
        for (uint32_t w : d)
            CHECK(w == 9);
    }
}
