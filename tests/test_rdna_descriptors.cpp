// rt::encode_texture_srv (the T# a shader-resource view leaves in the descriptor heap) against the
// frontend's decoder, shader::rdna::describe_texture: what one writes, the other must read back.
#include <doctest/doctest.h>
#include <vulkan/vulkan_core.h>

#include <cstdint>
#include <rt/dxgi_formats.hpp>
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
    CHECK_FALSE(
        rt::encode_texture_srv({0x100000, 30, 64, 32, 1, 1, false, 0x1688}, t)); // RGBA8 UINT
    CHECK_FALSE(rt::encode_texture_srv({0x100000, 42, 64, 32, 1, 1, false, 0x1688}, t)); // R32_UINT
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

// Oracle for the format table (written from the public tables, not from the code under test):
// DXGI format, GFX10 IMG_FORMAT (Mesa src/amd/registers/gfx10-rsrc.json, main 34d4699a), the
// VkFormat a view of it needs (vulkan_core.h) and the D3D channel each of R, G, B, A reads
// (0-3 = the view's X..W, 'z' = 0, 'o' = 1), for the identity component mapping.
namespace {
struct FormatCase {
    uint32_t dxgi, img;
    VkFormat vk;
    const char* rgba; // swizzle oracle
};
constexpr FormatCase kFloatFormats[] = {
    {2, 77, VK_FORMAT_R32G32B32A32_SFLOAT, "0123"},
    {10, 71, VK_FORMAT_R16G16B16A16_SFLOAT, "0123"},
    {11, 65, VK_FORMAT_R16G16B16A16_UNORM, "0123"},
    {13, 66, VK_FORMAT_R16G16B16A16_SNORM, "0123"},
    {16, 64, VK_FORMAT_R32G32_SFLOAT, "01zo"},
    {24, 50, VK_FORMAT_A2B10G10R10_UNORM_PACK32, "0123"},
    {26, 36, VK_FORMAT_B10G11R11_UFLOAT_PACK32, "012o"},
    {28, 56, VK_FORMAT_R8G8B8A8_UNORM, "0123"},
    {29, 130, VK_FORMAT_R8G8B8A8_SRGB, "0123"},
    {31, 57, VK_FORMAT_R8G8B8A8_SNORM, "0123"},
    {34, 29, VK_FORMAT_R16G16_SFLOAT, "01zo"},
    {35, 23, VK_FORMAT_R16G16_UNORM, "01zo"},
    {37, 24, VK_FORMAT_R16G16_SNORM, "01zo"},
    {41, 22, VK_FORMAT_R32_SFLOAT, "0zzo"},
    {49, 14, VK_FORMAT_R8G8_UNORM, "01zo"},
    {51, 15, VK_FORMAT_R8G8_SNORM, "01zo"},
    {54, 13, VK_FORMAT_R16_SFLOAT, "0zzo"},
    {56, 7, VK_FORMAT_R16_UNORM, "0zzo"},
    {58, 8, VK_FORMAT_R16_SNORM, "0zzo"},
    {61, 1, VK_FORMAT_R8_UNORM, "0zzo"},
    {63, 2, VK_FORMAT_R8_SNORM, "0zzo"},
    {65, 1, VK_FORMAT_R8_UNORM, "zzz0"},
    {67, 132, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, "012o"},
    {71, 169, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, "0123"},
    {72, 170, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, "0123"},
    {74, 171, VK_FORMAT_BC2_UNORM_BLOCK, "0123"},
    {75, 172, VK_FORMAT_BC2_SRGB_BLOCK, "0123"},
    {77, 173, VK_FORMAT_BC3_UNORM_BLOCK, "0123"},
    {78, 174, VK_FORMAT_BC3_SRGB_BLOCK, "0123"},
    {80, 175, VK_FORMAT_BC4_UNORM_BLOCK, "0zzo"},
    {81, 176, VK_FORMAT_BC4_SNORM_BLOCK, "0zzo"},
    {83, 177, VK_FORMAT_BC5_UNORM_BLOCK, "01zo"},
    {84, 178, VK_FORMAT_BC5_SNORM_BLOCK, "01zo"},
    {87, 56, VK_FORMAT_R8G8B8A8_UNORM, "2103"},
    {88, 56, VK_FORMAT_R8G8B8A8_UNORM, "210o"},
    {91, 130, VK_FORMAT_R8G8B8A8_SRGB, "2103"},
    {95, 179, VK_FORMAT_BC6H_UFLOAT_BLOCK, "012o"},
    {96, 180, VK_FORMAT_BC6H_SFLOAT_BLOCK, "012o"},
    {98, 181, VK_FORMAT_BC7_UNORM_BLOCK, "0123"},
    {99, 182, VK_FORMAT_BC7_SRGB_BLOCK, "0123"},
};
uint32_t expected_swizzle(char c) {
    return c == 'z'   ? vkenum::kSwizzleZero
           : c == 'o' ? vkenum::kSwizzleOne
                      : vkenum::kSwizzleR + static_cast<uint32_t>(c - '0');
}
} // namespace

TEST_CASE(
    "rdna T#: every float-class format round-trips to its VkFormat, swizzle and element size") {
    for (const FormatCase& f : kFloatFormats) {
        CAPTURE(f.dxgi);
        uint32_t t[8] = {};
        REQUIRE(rt::encode_texture_srv({0x100000, f.dxgi, 64, 32, 1, 1, false, 0x1688}, t));
        CHECK(((t[1] >> 20) & 0x1ff) == f.img); // DATA_FORMAT [60:52]
        const TextureView v = decode(t);
        CHECK(v.format == static_cast<uint32_t>(f.vk));
        for (unsigned c = 0; c < 4; ++c)
            CHECK(v.swizzle[c] == expected_swizzle(f.rgba[c]));
        // The element size the decoder reports is the one the layout (rt/texture_layout.hpp) uses.
        CHECK(v.texel_bytes == rt::format_info(f.dxgi).bytes);
    }
}

TEST_CASE("rdna T#: integer and unknown formats are refused (negative controls)") {
    uint32_t t[8] = {};
    for (uint32_t dxgi : {3u, 12u, 17u, 25u, 30u, 36u, 42u, 50u, 57u, 62u, 85u, 86u})
        CHECK_FALSE(rt::encode_texture_srv({0x100000, dxgi, 64, 32, 1, 1, false, 0x1688}, t));
    // A valid RGBA8 T# with DATA_FORMAT replaced by 32_UINT (20), an FMASK format (156) or an
    // unassigned number (155).
    REQUIRE(rt::encode_texture_srv({0x100000, 28, 64, 32, 1, 1, false, 0x1688}, t));
    for (uint32_t img : {20u, 156u, 155u}) {
        uint32_t u[8];
        for (unsigned i = 0; i < 8; ++i)
            u[i] = t[i];
        u[1] = (u[1] & ~(0x1ffu << 20)) | (img << 20);
        CHECK_FALSE(describe_texture(std::span<const uint32_t, 8>(u, 8)).has_value());
    }
}

// The rebased view's claim, checked against the layout itself: every subresource of the view lies
// at the same relative offset in the resource as in a texture of the rebased extent; and the
// refused case (an array view of part of the mip chain) is one where that does not hold.
TEST_CASE("rebased texture views: exact for one slice or whole mip chains, refused otherwise") {
    struct Shape {
        uint32_t w, h, layers, mips, format;
    };
    const Shape shapes[] = {{256, 256, 1, 9, 28},
                            {1280, 720, 6, 11, 56},
                            {100, 37, 3, 7, 71},
                            {64, 64, 8, 7, 98},
                            {3, 5, 2, 3, 10}};
    int checked = 0;
    for (const Shape& sh : shapes) {
        const rt::TextureShape r{
            3,        sh.w, sh.h, static_cast<uint16_t>(sh.layers), static_cast<uint16_t>(sh.mips),
            sh.format};
        for (uint32_t fm = 0; fm < sh.mips; ++fm)
            for (uint32_t lv = 1; fm + lv <= sh.mips; ++lv)
                for (uint32_t fs = 0; fs < sh.layers; ++fs)
                    for (uint32_t ns = 1; fs + ns <= sh.layers; ++ns) {
                        rt::RebasedView v{};
                        const bool ok = rt::rebase_texture_view(r, fm, lv, fs, ns, &v);
                        const rt::TextureShape t{3,
                                                 v.width,
                                                 v.height,
                                                 static_cast<uint16_t>(ns),
                                                 static_cast<uint16_t>(lv),
                                                 sh.format};
                        bool same = ok;
                        for (uint32_t s = 0; ok && s < ns; ++s)
                            for (uint32_t m = 0; m < lv; ++m) {
                                rt::SubresourceLayout a{}, b{};
                                REQUIRE(rt::subresource_layout(r, (fs + s) * sh.mips + fm + m, &a));
                                REQUIRE(rt::subresource_layout(t, s * lv + m, &b));
                                same &= a.offset == v.offset + b.offset && a.bytes == b.bytes &&
                                        a.row_pitch == b.row_pitch;
                            }
                        CAPTURE(sh.w);
                        CAPTURE(fm);
                        CAPTURE(lv);
                        CAPTURE(fs);
                        CAPTURE(ns);
                        CHECK(ok == (ns == 1 || (fm == 0 && lv == sh.mips)));
                        if (ok)
                            CHECK(same);
                        ++checked;
                    }
    }
    CHECK(checked > 300);
    // Control: the refused shape really is inexact (slices 1-2, mips 1..: the slice stride of a
    // texture of the rebased size is smaller than the resource's).
    const rt::TextureShape r{3, 64, 64, 4, 7, 28};
    rt::SubresourceLayout a{}, b{}, first{};
    REQUIRE(rt::subresource_layout(r, 1 * 7 + 1, &first));
    REQUIRE(rt::subresource_layout(r, 2 * 7 + 1, &a));
    REQUIRE(rt::subresource_layout({3, 32, 32, 2, 6, 28}, 1 * 6 + 0, &b));
    CHECK(a.offset != first.offset + b.offset);
}

// rt::encode_texture_uav: the storage T# of a texture UAV, read by the translator's image_load /
// image_store emulation (Helios, d3d12_xs rdna_table_entry: base, DATA_FORMAT, WIDTH, HEIGHT, TYPE,
// SW_MODE, DEPTH). Decoded here field by field with those same formulas.
namespace {
struct UavFields {
    uint64_t base;
    uint32_t format, width, height, type, sw_mode, depth, last_level, sel;
};
UavFields uav_fields(const uint32_t* w) {
    UavFields f{};
    f.base = (w[0] | (uint64_t{w[1] & 0xff} << 32)) << 8;
    f.format = (w[1] >> 20) & 0x1ff;
    f.width = (((w[1] >> 30) & 3) | (w[2] & 0x3fff) << 2) + 1;
    f.height = ((w[2] >> 14) & 0x3fff) + 1;
    f.type = w[3] >> 28;
    f.sw_mode = (w[3] >> 20) & 0x1f;
    f.depth = f.type == 10 || f.type == 13 ? (w[4] & 0x1fff) + 1 : 1;
    f.last_level = (w[3] >> 16) & 0xf;
    f.sel = w[3] & 0xfff;
    return f;
}
} // namespace

TEST_CASE("rdna storage T#: 2D and 2D array UAVs are the SRV encoder's words") {
    uint32_t u[8] = {}, s[8] = {};
    REQUIRE(rt::encode_texture_uav({0x200000, 28, 9, 640, 360, 1}, u));
    REQUIRE(rt::encode_texture_srv({0x200000, 28, 640, 360, 1, 1, false, 0x1688}, s));
    for (unsigned i = 0; i < 8; ++i)
        CHECK(u[i] == s[i]);
    REQUIRE(rt::encode_texture_uav({0x200000, 10, 13, 64, 64, 6}, u));
    REQUIRE(rt::encode_texture_srv({0x200000, 10, 64, 64, 1, 6, true, 0x1688}, s));
    for (unsigned i = 0; i < 8; ++i)
        CHECK(u[i] == s[i]);
}

TEST_CASE("rdna storage T#: 3D and 1D UAVs, integer formats") {
    uint32_t u[8] = {};
    // 311b9e5f's u6: a 3D R32_UINT texture (Helios's census: format 0x2a, dimension 8).
    REQUIRE(rt::encode_texture_uav({0xba3070000ull, 42, 10, 33, 33, 33}, u));
    UavFields f = uav_fields(u);
    CHECK(f.base == 0xba3070000ull);
    CHECK(f.format == 20); // 32_UINT
    CHECK(f.width == 33);
    CHECK(f.height == 33);
    CHECK(f.depth == 33);
    CHECK(f.type == 10);
    CHECK(f.sw_mode == 0);
    CHECK(f.last_level == 0);
    CHECK(f.sel == (4u | (0u << 3) | (0u << 6) | (1u << 9))); // R, 0, 0, 1
    CHECK((u[5] | u[6] | u[7]) == 0);
    // The grading LUT itself (Helios, RAI-17 038e3a5b: placed resource #49 of the owner session,
    // the 3D R32_UINT views being null views): 33^3 R16G16B16A16_FLOAT, written by compute
    // 311b9e5f through this T# and sampled by PS a2f907d8 as a 3D SRV of the same layout.
    REQUIRE(rt::encode_texture_uav({0x4f2a00000ull, 10, 10, 33, 33, 33}, u));
    f = uav_fields(u);
    CHECK(f.base == 0x4f2a00000ull);
    CHECK(f.format == 71); // 16_16_16_16_FLOAT
    CHECK(f.width == 33);
    CHECK(f.height == 33);
    CHECK(f.depth == 33);
    CHECK(f.type == 10);
    CHECK(f.sw_mode == 0);
    CHECK(f.sel == (4u | (5u << 3) | (6u << 6) | (7u << 9))); // R, G, B, A
    // A 1D R8G8B8A8_UINT texture of 1024 texels.
    REQUIRE(rt::encode_texture_uav({0x10000, 30, 8, 1024, 1, 1}, u));
    f = uav_fields(u);
    CHECK(f.format == 60); // 8_8_8_8_UINT
    CHECK(f.width == 1024);
    CHECK(f.height == 1);
    CHECK(f.depth == 1);
    CHECK(f.type == 8);
    CHECK(u[4] == 0);
    // Formats of the translator's image_store list (1 / 20 / 22 / 56 / 77) from their DXGI views.
    const struct {
        uint32_t dxgi, img;
    } fmt[] = {{61, 1}, {42, 20}, {41, 22}, {28, 56}, {2, 77}};
    for (const auto& x : fmt) {
        REQUIRE(rt::encode_texture_uav({0x10000, x.dxgi, 9, 16, 16, 1}, u));
        CHECK(uav_fields(u).format == x.img);
    }
}

TEST_CASE("rdna storage T#: views outside the subset are refused (negative controls)") {
    uint32_t u[8] = {7, 7, 7, 7, 7, 7, 7, 7};
    CHECK_FALSE(rt::encode_texture_uav({0x10000, 42, 12, 16, 1, 4}, u));  // 1D array: no type here
    CHECK_FALSE(rt::encode_texture_uav({0x10000, 42, 8, 16, 2, 1}, u));   // 1D with a height
    CHECK_FALSE(rt::encode_texture_uav({0x10000, 42, 9, 16, 16, 2}, u));  // 2D with a depth
    CHECK_FALSE(rt::encode_texture_uav({0x10010, 42, 9, 16, 16, 1}, u));  // not 256-byte aligned
    CHECK_FALSE(rt::encode_texture_uav({0x10000, 85, 9, 16, 16, 1}, u));  // B5G6R5: no IMG format here
    CHECK_FALSE(rt::encode_texture_uav({0x10000, 42, 10, 16, 16, 0}, u)); // no depth
    for (unsigned i = 0; i < 8; ++i)
        CHECK(u[i] == 7); // words untouched
    // The SRV encoder still refuses the integer formats the storage path takes.
    CHECK(rt::encode_texture_uav({0x10000, 42, 9, 16, 16, 1}, u));
    CHECK_FALSE(rt::encode_texture_srv({0x10000, 42, 16, 16, 1, 1, false, 0x1688}, u));
}
