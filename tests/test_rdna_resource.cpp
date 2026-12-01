// RDNA2 descriptors seen from Vulkan (libs/shader/src/rdna/resource.cpp): T# / S# decoding,
// explicit refusals, and descriptor provenance of image_sample.
#include <cstring>
#include <doctest/doctest.h>
#include <vulkan/vulkan_core.h>

#include "../libs/shader/src/rdna/resource.hpp"
#include "../libs/shader/src/rdna/interp.hpp"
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
    auto m = describe_texture(mips);
    REQUIRE(m.has_value());
    CHECK(m->levels == 4); // 8x8: the full chain
    mips[3] = (mips[3] & ~(15u << 16)) | (4u << 16); // five levels of an 8x8 image
    CHECK_FALSE(describe_texture(mips).has_value());
    mips[3] = (mips[3] & ~(15u << 16)) | (1u << 12); // base_level 1
    CHECK_FALSE(describe_texture(mips).has_value());
}

TEST_CASE("rdna resource: 2D array T# and the 2D pitch field") {
    auto t = tsharp(56, 16, 8, 0, 13);
    t[4] = 4; // DEPTH: last layer 4
    auto a = describe_texture(t);
    REQUIRE_MESSAGE(a.has_value(), (a ? "" : a.error()));
    CHECK(a->arrayed);
    CHECK(a->layers == 5);
    t[4] = 0; // a one-layer array is still an array
    a = describe_texture(t);
    REQUIRE(a.has_value());
    CHECK(a->arrayed);
    CHECK(a->layers == 1);
    t[4] = 4u | (2u << 16); // BASE_ARRAY 2
    auto based = describe_texture(t);
    REQUIRE_FALSE(based.has_value());
    CHECK(based.error().find("base array") != std::string::npos);
    // 2D: DEPTH (and PITCH_MSB) hold pitch - 1; accepted only when the pitch is the width.
    auto p = tsharp(56, 16, 8);
    auto plain = describe_texture(p);
    REQUIRE(plain.has_value());
    CHECK_FALSE(plain->arrayed);
    CHECK(plain->layers == 1);
    p[4] = 15;
    CHECK(describe_texture(p).has_value());
    p[4] = 31;
    auto wide = describe_texture(p);
    REQUIRE_FALSE(wide.has_value());
    CHECK(wide.error().find("pitch") != std::string::npos);
    p[4] = 15u | (1u << 13); // PITCH_MSB set: pitch 8192 + 16
    CHECK_FALSE(describe_texture(p).has_value());
}

TEST_CASE("rdna resource: 3D T# (depth, view type, one level) and 3D bindings") {
    auto t = tsharp(56, 16, 8, 0, 10);
    t[4] = 6; // DEPTH: depth - 1
    auto d = describe_texture(t);
    REQUIRE_MESSAGE(d.has_value(), (d ? "" : d.error()));
    CHECK(d->depth == 7);
    CHECK(d->view_type == VK_IMAGE_VIEW_TYPE_3D);
    CHECK_FALSE(d->arrayed);
    CHECK(d->layers == 1);
    CHECK(tsharp(56, 16, 8).size() == 8);
    CHECK(describe_texture(tsharp(56, 16, 8))->view_type == VK_IMAGE_VIEW_TYPE_2D);
    auto arr = tsharp(56, 16, 8, 0, 13);
    CHECK(describe_texture(arr)->view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    auto mips = t;
    mips[3] |= 1u << 16; // last_level 1: mipmapped 3D refused (layout of the levels unknown)
    auto m = describe_texture(mips);
    REQUIRE_FALSE(m.has_value());
    CHECK(m.error().find("3D mip") != std::string::npos);
    auto based = t;
    based[4] |= 1u << 16; // BASE_ARRAY on a 3D T#
    CHECK_FALSE(describe_texture(based).has_value());
    // MIMG dim 3D samples: bindings with dim 2 (a 3D view), distinct from a 2D use of the T#.
    auto w = rdna_test::assemble(R"(
  image_sample_l v[8:11], v[2:5], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_3D
  image_sample_lz v[12:15], v[2:3], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D
  s_endpgm
)");
    if (!w)
        return;
    auto p = decode(*w);
    REQUIRE(p.has_value());
    auto b = find_texture_bindings(*p, 40);
    REQUIRE_MESSAGE(b.has_value(), (b ? "" : b.error()));
    REQUIRE(b->bindings.size() == 2);
    CHECK(b->bindings[0].dim == 2);
    CHECK(b->bindings[1].dim == 1);
}

TEST_CASE("rdna resource: dim 2D_ARRAY samples make arrayed bindings") {
    auto w = rdna_test::assemble(R"(
  image_sample_lz v[8:11], [v2, v3, v7], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D_ARRAY
  image_sample_lz v[12:15], v[2:3], s[32:39], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D
  s_endpgm
)", true);
    if (!w) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    auto p = decode(*w);
    REQUIRE(p.has_value());
    REQUIRE((*p)[0].nsa_dwords == 1);
    CHECK(mimg_address((*p)[0], 0) == 2);
    CHECK(mimg_address((*p)[0], 1) == 3);
    CHECK(mimg_address((*p)[0], 2) == 7);
    CHECK(mimg_address((*p)[1], 1) == 3); // contiguous: vaddr + k
    auto b = find_texture_bindings(*p, 40);
    REQUIRE_MESSAGE(b.has_value(), (b ? "" : b.error()));
    REQUIRE(b->bindings.size() == 2);
    CHECK(b->bindings[0].arrayed);
    CHECK_FALSE(b->bindings[1].arrayed);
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
    refused({5u << 9, 0, 0, 0}, "aniso"); // ratio 5: beyond 16:1
    refused({1u << 15, 0, 0, 0}, "unnormalized");
    refused({1u << 29, 0, 0, 0}, "filter_mode"); // min reduction
    refused({0, 0, 1u << 24, 0}, "z filter");
}

TEST_CASE("rdna resource: anisotropic S# (the title's textured draw, boot s14)") {
    // Ratio 2 (4:1) with anisotropic-linear mag and min filters, mip linear.
    auto r = describe_sampler(std::array<uint32_t, 4>{2u << 9, 0, (3u << 20) | (3u << 22) | (2u << 26), 0});
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error()));
    CHECK(r->mag_filter == VK_FILTER_LINEAR);
    CHECK(r->min_filter == VK_FILTER_LINEAR);
    CHECK(r->max_anisotropy == doctest::Approx(4.0));
    // The same ratio with plain bilinear filters: no anisotropic filtering.
    auto b = describe_sampler(std::array<uint32_t, 4>{2u << 9, 0, (1u << 20) | (1u << 22), 0});
    REQUIRE(b.has_value());
    CHECK(b->max_anisotropy == doctest::Approx(1.0));
    // Anisotropic point: nearest, with anisotropy; ratio 4 is 16:1.
    auto p = describe_sampler(std::array<uint32_t, 4>{4u << 9, 0, (2u << 20) | (2u << 22), 0});
    REQUIRE(p.has_value());
    CHECK(p->mag_filter == VK_FILTER_NEAREST);
    CHECK(p->max_anisotropy == doctest::Approx(16.0));
    // Anisotropic filters with ratio 0: 1:1, off.
    auto z = describe_sampler(std::array<uint32_t, 4>{0, 0, (3u << 20) | (3u << 22), 0});
    REQUIRE(z.has_value());
    CHECK(z->max_anisotropy == doctest::Approx(1.0));
}

namespace {

// A flat guest memory for the tests: dword i holds a recognisable, i-dependent value unless set.
struct Guest {
    static constexpr uint64_t kBase = 0x20000;
    std::vector<uint32_t> words = std::vector<uint32_t>(4096);
    Guest() {
        for (size_t i = 0; i < words.size(); ++i)
            words[i] = static_cast<uint32_t>(0x5000000u + i);
    }
    bool dword(uint64_t a, uint32_t* out) const {
        if (a < kBase || a + 4 > kBase + words.size() * 4 || (a & 3) != 0)
            return false;
        *out = words[(a - kBase) / 4];
        return true;
    }
};

// Checks every sample site: the descriptor evaluate() computes from the user SGPRs equals what the
// interpreter, executing the program's own instructions up to that sample, leaves in the SGPRs.
void check_against_interpreter(const std::string& text, const std::vector<uint32_t>& user,
                               Guest& guest, size_t expected_pairs) {
    auto w = rdna_test::assemble(text, true);
    REQUIRE(w);
    auto p = decode(*w);
    REQUIRE(p.has_value());
    auto b = find_texture_bindings(*p, static_cast<uint32_t>(user.size()));
    REQUIRE_MESSAGE(b.has_value(), (b ? "" : b.error()));
    CHECK(b->bindings.size() == expected_pairs);
    const ReadDword read = [&](uint64_t a, uint32_t* out) { return guest.dword(a, out); };
    size_t reached = 0;
    for (size_t i = 0; i < p->size(); ++i) {
        const Inst& in = (*p)[i];
        if (!in.name || std::string(in.name).rfind("image_sample", 0) != 0)
            continue;
        std::vector<Inst> prefix(p->begin(), p->begin() + static_cast<std::ptrdiff_t>(i));
        Inst end{};
        end.format = Format::sopp;
        end.name = "s_endpgm";
        end.offset = in.offset;
        prefix.push_back(end);
        Wave wave;
        for (size_t k = 0; k < user.size(); ++k)
            wave.s[k] = user[k];
        wave.s[op::kExecLo] = 0xffffffffu;
        Memory memory{[&](uint64_t a, void* out, uint32_t n) {
                          for (uint32_t k = 0; k < n; k += 4) {
                              uint32_t v = 0;
                              if (!guest.dword(a + k, &v))
                                  return false;
                              std::memcpy(static_cast<uint8_t*>(out) + k, &v, 4);
                          }
                          return true;
                      },
                      [](uint64_t, const void*, uint32_t) { return false; },
                      {},
                      {}};
        // A branch past the sample (a path that skips it) leaves the prefix: only sites on the
        // executed path are compared.
        auto run_result = run(prefix, wave, memory);
        if (!run_result)
            continue;
        uint32_t index = ~0u;
        for (const auto& [offset, binding] : b->sites)
            if (offset == in.offset)
                index = binding;
        REQUIRE(index < b->bindings.size());
        uint32_t t[8] = {}, s[4] = {};
        REQUIRE(evaluate(b->nodes, b->bindings[index].image, user, read, t));
        REQUIRE(evaluate(b->nodes, b->bindings[index].sampler, user, read, s));
        for (unsigned k = 0; k < 8; ++k)
            CHECK(t[k] == wave.s[in.srsrc * 4u + k]);
        for (unsigned k = 0; k < 4; ++k)
            CHECK(s[k] == wave.s[in.ssamp * 4u + k]);
        ++reached;
    }
    CHECK(reached > 0);
}

bool refused(const std::string& text, const char* what) {
    auto words = rdna_test::assemble(text, true);
    REQUIRE(words);
    auto prog = decode(*words);
    REQUIRE(prog.has_value());
    auto r = find_texture_bindings(*prog, 13);
    REQUIRE_FALSE(r.has_value());
    CHECK_MESSAGE(r.error().find(what) != std::string::npos, r.error());
    return true;
}

const std::string kSample =
    "image_sample v[0:3], v[2:3], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D\n";

} // namespace

TEST_CASE("rdna resource: descriptor expressions equal the interpreter's registers") {
    if (!rdna_test::assemble("s_endpgm\n", true)) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Guest guest;
    // s8 / s11: 32-bit table addresses, s9: sampler index (user), s10: primitive mask.
    std::vector<uint32_t> user(13, 0);
    user[8] = static_cast<uint32_t>(Guest::kBase);
    user[9] = 3;
    user[11] = static_cast<uint32_t>(Guest::kBase + 0x800);
    // user-SGPR index
    check_against_interpreter(
        "s_mov_b32 s10, s11\ns_mov_b32 s11, 0\ns_lshl_b32 s9, s9, 4\n"
        "s_load_dwordx4 s[16:19], s[10:11], s9\ns_mov_b32 s9, 0\n"
        "s_load_dwordx8 s[24:31], s[8:9], 0x40\n" + kSample + "s_endpgm\n",
        user, guest, 1);
    // index read from a constant buffer (V# at table + 0: base = table + 0x400, stride 16)
    guest.words[0] = static_cast<uint32_t>(Guest::kBase + 0x400);
    guest.words[1] = 16u << 16;
    guest.words[2] = 8;
    guest.words[(0x400 + 0x24) / 4] = 5; // the sampler index
    guest.words[(0x400 + 0x28) / 4] = 2; // the image index
    check_against_interpreter(
        "s_mov_b32 s9, 0\ns_load_dwordx4 s[20:23], s[8:9], 0x0\n"
        "s_buffer_load_dword s32, s[20:23], 0x24\ns_buffer_load_dword s33, s[20:23], 0x28\n"
        "s_lshl_b32 s32, s32, 4\ns_lshl_b32 s33, s33, 5\n"
        "s_mov_b32 s12, s11\ns_mov_b32 s13, 0\n"
        "s_load_dwordx4 s[16:19], s[12:13], s32\ns_load_dwordx8 s[24:31], s[8:9], s33\n" +
            kSample + "s_endpgm\n",
        user, guest, 1);
    // halves of a 16-dword load, a pointer loaded from memory, literals with s_bfm; two pairs
    guest.words[0x300 / 4] = static_cast<uint32_t>(Guest::kBase + 0x600); // a table pointer
    guest.words[0x304 / 4] = 0;
    check_against_interpreter(
        "s_mov_b32 s9, 0\ns_load_dwordx16 s[24:39], s[8:9], 0x40\n"
        "s_load_dwordx2 s[40:41], s[8:9], 0x300\ns_load_dwordx4 s[16:19], s[40:41], 0x10\n" +
            kSample +
            "s_movk_i32 s48, 0x92\ns_bfm_b32 s49, 2, 22\ns_mov_b64 s[50:51], 0x14000000\n"
            "image_sample v[4:7], v[2:3], s[32:39], s[48:51] dmask:0xf dim:SQ_RSRC_IMG_2D\n"
            "s_endpgm\n",
        user, guest, 2);
    // control flow that does not change the descriptors; and a loop around the sample
    check_against_interpreter(
        "s_mov_b32 s9, 0\ns_load_dwordx8 s[24:31], s[8:9], 0x40\n"
        "s_load_dwordx4 s[16:19], s[8:9], 0x20\ns_cmp_eq_u32 s10, 0\ns_cbranch_scc0 1\ns_nop 0\n" +
            kSample + "s_endpgm\n",
        user, guest, 1);
    check_against_interpreter(
        "s_mov_b32 s9, 0\ns_load_dwordx8 s[24:31], s[8:9], 0x40\n"
        "s_load_dwordx4 s[16:19], s[8:9], 0x20\ns_mov_b32 s20, 2\n" +
            kSample +
            "s_sub_u32 s20, s20, 1\ns_cmp_lg_u32 s20, 0\ns_cbranch_scc1 -6\ns_endpgm\n",
        user, guest, 1);
}

TEST_CASE("rdna resource: folded scalar constants and composed index ops equal the interpreter's registers") {
    if (!rdna_test::assemble("s_endpgm\n", true)) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Guest guest;
    std::vector<uint32_t> user(13, 0);
    user[8] = static_cast<uint32_t>(Guest::kBase);
    user[12] = 0x00070002u; // two 16-bit table indices in one user SGPR
    // The title's static S#s (PS ab93ace0): s_bfm_b64 and a 64-bit literal; s_brev_b32.
    const std::string t = "s_mov_b32 s9, 0\ns_load_dwordx8 s[24:31], s[8:9], 0x40\n";
    check_against_interpreter(t + "s_bfm_b64 s[16:17], 2, 54\ns_mov_b64 s[18:19], 0x14500000\n" + kSample +
                                  "s_endpgm\n",
                              user, guest, 1);
    check_against_interpreter(t + "s_brev_b32 s16, 0x1b6\ns_bfm_b32 s17, 2, 22\ns_not_b32 s18, 0x7f\n"
                                  "s_mov_b32 s19, 0\n" + kSample + "s_endpgm\n",
                              user, guest, 1);
    // A 64-bit fold from SGPR constants (both dwords), and one from an earlier fold.
    check_against_interpreter(t + "s_mov_b64 s[40:41], 3\ns_lshl_b64 s[16:17], s[40:41], 33\n"
                                  "s_bfm_b64 s[42:43], 4, 8\ns_xor_b64 s[18:19], s[42:43], -1\n" + kSample +
                                  "s_endpgm\n",
                              user, guest, 1);
    // Table indices from the halves of a user SGPR (the title's s_pack_ll_b32_b16 s10, s12, 0),
    // and the other composed ops, each feeding a load offset.
    check_against_interpreter("s_mov_b32 s9, 0\ns_pack_ll_b32_b16 s10, s12, 0\ns_lshl_b32 s10, s10, 5\n"
                              "s_load_dwordx8 s[24:31], s[8:9], s10\n"
                              "s_pack_hh_b32_b16 s11, s12, 0\ns_lshl2_add_u32 s11, s11, 0x10\n"
                              "s_load_dwordx4 s[16:19], s[8:9], s11\n" + kSample + "s_endpgm\n",
                              user, guest, 1);
    check_against_interpreter("s_mov_b32 s9, 0\ns_pack_lh_b32_b16 s10, s12, 0xffff0000\n"
                              "s_andn2_b32 s10, s10, 0xffff0000\ns_lshl_b32 s10, s10, 5\n"
                              "s_load_dwordx8 s[24:31], s[8:9], s10\n"
                              "s_orn2_b32 s11, 0, -1\ns_lshl3_add_u32 s11, s12, s11\n"
                              "s_and_b32 s11, s11, 0xff0\ns_load_dwordx4 s[16:19], s[8:9], s11\n" + kSample +
                                  "s_endpgm\n",
                              user, guest, 1);
}

TEST_CASE("rdna resource: untraceable descriptors are refused") {
    if (!rdna_test::assemble("s_endpgm\n", true)) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    const std::string loads =
        "s_mov_b32 s9, 0\ns_load_dwordx8 s[24:31], s[8:9], 0x0\ns_load_dwordx4 s[16:19], "
        "s[8:9], 0x20\n";
    // overwritten by an instruction the expressions do not cover
    CHECK(refused(loads + "s_cselect_b32 s25, 1, 2\n" + kSample + "s_endpgm\n", "not traceable"));
    // a base that is not a user SGPR or a loaded value
    CHECK(refused("s_mov_b32 s9, 0\ns_load_dwordx8 s[24:31], s[20:21], 0x0\ns_load_dwordx4 "
                  "s[16:19], s[8:9], 0x20\n" + kSample + "s_endpgm\n",
                  "T#"));
    // from a vector register: per-lane, not computable by the CPU
    CHECK(refused(loads + "v_readfirstlane_b32 s16, v4\n" + kSample + "s_endpgm\n", "S#"));
    // not folded: a source that is not known, an instruction that reads its own destination
    // (s_bitset1), the PC (s_getpc), SCC (s_cselect, above) or EXEC
    CHECK(refused(loads + "s_bfm_b64 s[16:17], s40, 54\n" + kSample + "s_endpgm\n", "S#"));
    CHECK(refused(loads + "s_mov_b32 s16, 0\ns_bitset1_b32 s16, 3\n" + kSample + "s_endpgm\n", "S#"));
    CHECK(refused(loads + "s_getpc_b64 s[16:17]\n" + kSample + "s_endpgm\n", "S#"));
    CHECK(refused(loads + "s_and_b64 s[16:17], exec, 3\n" + kSample + "s_endpgm\n", "S#"));
    // two paths that give different descriptors
    CHECK(refused(loads + "s_cmp_eq_u32 s10, 0\ns_cbranch_scc0 1\ns_mov_b32 s25, 7\n" + kSample +
                      "s_endpgm\n",
                  "not traceable"));
}

TEST_CASE("rdna resource: evaluate refuses bad node lists and failed reads") {
    std::vector<ExprNode> nodes{{ExprNode::user, -1, -1, -1, -1, 20}};
    const int32_t root[1] = {0};
    uint32_t out[1] = {};
    const std::vector<uint32_t> user(13, 0);
    const ReadDword none = [](uint64_t, uint32_t*) { return false; };
    CHECK_FALSE(evaluate(nodes, root, user, none, out)); // user SGPR out of range
    nodes = {{ExprNode::add, 0, 0, -1, -1, 0}};
    CHECK_FALSE(evaluate(nodes, root, user, none, out)); // operand not earlier
    nodes = {{ExprNode::constant, -1, -1, -1, -1, 0x1000},
             {ExprNode::constant, -1, -1, -1, -1, 0},
             {ExprNode::load, 0, 1, 1, -1, 0}};
    const int32_t load[1] = {2};
    CHECK_FALSE(evaluate(nodes, load, user, none, out)); // unreadable memory
    const int32_t bad[1] = {7};
    CHECK_FALSE(evaluate(nodes, bad, user, none, out));
}
