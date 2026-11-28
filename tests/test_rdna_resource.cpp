// RDNA2 descriptors seen from Vulkan (libs/shader/src/rdna/resource.cpp): T# / S# decoding,
// explicit refusals, and descriptor provenance of image_sample.
#include <doctest/doctest.h>
#include <vulkan/vulkan_core.h>

#include "../libs/shader/src/rdna/resource.hpp"
#include "rdna_test_util.hpp"

using namespace shader::rdna;

// The frontend's Vulkan enum values, checked against the Vulkan headers.
static_assert(vkenum::kFormatR8Unorm == VK_FORMAT_R8_UNORM);
static_assert(vkenum::kFormatR8G8B8A8Unorm == VK_FORMAT_R8G8B8A8_UNORM);
static_assert(vkenum::kFormatR32Sfloat == VK_FORMAT_R32_SFLOAT);
static_assert(vkenum::kFormatR32G32B32A32Sfloat == VK_FORMAT_R32G32B32A32_SFLOAT);
static_assert(vkenum::kSwizzleZero == VK_COMPONENT_SWIZZLE_ZERO);
static_assert(vkenum::kSwizzleOne == VK_COMPONENT_SWIZZLE_ONE);
static_assert(vkenum::kSwizzleR == VK_COMPONENT_SWIZZLE_R &&
              vkenum::kSwizzleR + 3 == VK_COMPONENT_SWIZZLE_A);
static_assert(vkenum::kFilterNearest == VK_FILTER_NEAREST &&
              vkenum::kFilterLinear == VK_FILTER_LINEAR);
static_assert(vkenum::kMipmapNearest == VK_SAMPLER_MIPMAP_MODE_NEAREST &&
              vkenum::kMipmapLinear == VK_SAMPLER_MIPMAP_MODE_LINEAR);
static_assert(vkenum::kAddressRepeat == VK_SAMPLER_ADDRESS_MODE_REPEAT &&
              vkenum::kAddressMirroredRepeat == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT &&
              vkenum::kAddressClampToEdge == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE &&
              vkenum::kAddressMirrorClampToEdge == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE);

namespace {
// T#: 2D linear, format, width x height, dst_sel BGRA, at a 256-aligned address.
std::array<uint32_t, 8> tsharp(uint32_t format, uint32_t w, uint32_t h, uint32_t sw = 0,
                               uint32_t type = 9) {
    std::array<uint32_t, 8> t{};
    const uint64_t a8 = 0x12345600ull >> 8;
    t[0] = static_cast<uint32_t>(a8);
    t[1] = (format << 20) | (((w - 1) & 3) << 30);
    t[2] = ((w - 1) >> 2) | ((h - 1) << 14) | (1u << 31);
    t[3] = 6u | (5u << 3) | (4u << 6) | (7u << 9) | (sw << 20) | (type << 28);
    return t;
}
} // namespace

TEST_CASE("rdna resource: T# to a Vulkan view") {
    auto t = tsharp(56, 100, 37);
    auto d = describe_texture(t);
    REQUIRE_MESSAGE(d.has_value(), (d ? "" : d.error()));
    CHECK(d->address == 0x12345600ull);
    CHECK(d->format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(d->width == 100);
    CHECK(d->height == 37);
    CHECK(d->swizzle[0] == VK_COMPONENT_SWIZZLE_B);
    CHECK(d->swizzle[2] == VK_COMPONENT_SWIZZLE_R);
    CHECK(d->swizzle[3] == VK_COMPONENT_SWIZZLE_A);
    // refusals name the field
    auto tiled = describe_texture(tsharp(56, 8, 8, 9));
    REQUIRE_FALSE(tiled.has_value());
    CHECK(tiled.error().find("SW mode") != std::string::npos);
    auto bc = describe_texture(tsharp(110, 8, 8));
    REQUIRE_FALSE(bc.has_value());
    CHECK(bc.error().find("data format") != std::string::npos);
    auto cube = describe_texture(tsharp(56, 8, 8, 0, 11));
    REQUIRE_FALSE(cube.has_value());
    CHECK(cube.error().find("type") != std::string::npos);
    auto mips = tsharp(56, 8, 8);
    mips[3] |= 3u << 16; // last_level 3
    CHECK_FALSE(describe_texture(mips).has_value());
}

TEST_CASE("rdna resource: S# to a Vulkan sampler") {
    std::array<uint32_t, 4> s{};
    s[0] = 2u | (0u << 3) | (1u << 6); // clamp x edge, y wrap, z mirror
    s[1] = (0x100u) | (0x380u << 12);  // min lod 1.0, max lod 3.5
    s[2] = 0x3f00u | (1u << 20) | (0u << 22) |
           (2u << 26); // lod bias -1.0 (s6.8), mag linear, min point, mip linear
    auto r = describe_sampler(s);
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error()));
    CHECK(r->address[0] == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    CHECK(r->address[1] == VK_SAMPLER_ADDRESS_MODE_REPEAT);
    CHECK(r->address[2] == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT);
    CHECK(r->mag_filter == VK_FILTER_LINEAR);
    CHECK(r->min_filter == VK_FILTER_NEAREST);
    CHECK(r->mipmap_mode == VK_SAMPLER_MIPMAP_MODE_LINEAR);
    CHECK(r->min_lod == doctest::Approx(1.0));
    CHECK(r->max_lod == doctest::Approx(3.5));
    CHECK(r->lod_bias == doctest::Approx(-1.0)); // 0x3f00 in 14 bits = -256 / 256
    auto refused = [](std::array<uint32_t, 4> v, const char* what) {
        auto x = describe_sampler(v);
        REQUIRE_FALSE(x.has_value());
        CHECK_MESSAGE(x.error().find(what) != std::string::npos, x.error());
    };
    refused({6u, 0, 0, 0}, "clamp");      // ClampBorder
    refused({1u << 9, 0, 0, 0}, "aniso"); // 2:1
    refused({1u << 15, 0, 0, 0}, "unnormalized");
    refused({1u << 29, 0, 0, 0}, "filter_mode"); // min reduction
    refused({0, 0, 2u << 20, 0}, "mag filter");  // aniso-point
}

TEST_CASE("rdna resource: descriptor provenance of image_sample") {
    // The title's sampling PS shape (PS 2019f2ef2d6da607): T# from the table at s8, S# from the
    // table at s11 indexed by s9 * 16.
    const char* title =
        "s_mov_b32 s10, s11\ns_mov_b32 s11, 0\ns_lshl_b32 s9, s9, 4\n"
        "s_load_dwordx4 s[16:19], s[10:11], s9\ns_mov_b32 s9, 0\n"
        "s_load_dwordx8 s[24:31], s[8:9], 0x40\ns_waitcnt lgkmcnt(0)\n"
        "image_sample v[0:3], v[2:3], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D\ns_endpgm\n";
    auto w = rdna_test::assemble(title, true);
    if (!w) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    auto p = decode(*w);
    REQUIRE(p.has_value());
    auto b = find_texture_bindings(*p, 13);
    REQUIRE_MESSAGE(b.has_value(), (b ? "" : b.error()));
    REQUIRE(b->size() == 1);
    const auto& t = (*b)[0];
    CHECK(t.image.kind == DescriptorSource::Kind::table32);
    CHECK(t.image.sgpr == 8);
    CHECK(t.image.offset == 0x40);
    CHECK(t.image.index_sgpr == -1);
    CHECK(t.sampler.kind == DescriptorSource::Kind::table32);
    CHECK(t.sampler.sgpr == 11);
    CHECK(t.sampler.index_sgpr == 9);
    CHECK(t.sampler.index_shift == 4);
    const uint32_t sg[13] = {0, 0, 0, 0, 0, 0, 0, 0, 0x1000, 3, 0, 0x2000, 0};
    CHECK(descriptor_address(t.image, sg) == 0x1040u);
    CHECK(descriptor_address(t.sampler, sg) == 0x2000u + 3 * 16);

    // Negative: the T# SGPRs overwritten after the load, descriptors from a non-user SGPR, a
    // branch before the sample.
    auto refuse = [](const std::string& text, const char* what) {
        auto words = rdna_test::assemble(text, true);
        REQUIRE(words);
        auto prog = decode(*words);
        REQUIRE(prog.has_value());
        auto r = find_texture_bindings(*prog, 13);
        REQUIRE_FALSE(r.has_value());
        CHECK_MESSAGE(r.error().find(what) != std::string::npos, r.error());
    };
    const std::string sample =
        "image_sample v[0:3], v[2:3], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D\ns_endpgm\n";
    refuse("s_mov_b32 s9, 0\ns_load_dwordx8 s[24:31], s[8:9], 0x0\ns_load_dwordx4 s[16:19], "
           "s[8:9], 0x20\n"
           "s_add_u32 s25, s25, 1\n" +
               sample,
           "not traceable");
    refuse("s_mov_b32 s9, 0\ns_load_dwordx8 s[24:31], s[20:21], 0x0\ns_load_dwordx4 s[16:19], "
           "s[8:9], 0x20\n" +
               sample,
           "not traceable");
    refuse("s_mov_b32 s9, 0\ns_load_dwordx8 s[24:31], s[8:9], 0x0\ns_load_dwordx4 s[16:19], "
           "s[8:9], 0x20\n"
           "s_cbranch_scc0 1\ns_nop 0\n" +
               sample,
           "control flow");
}
