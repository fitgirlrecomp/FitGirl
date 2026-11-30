// The xshader C ABI (libs/shader/include/shader/shader_c.h) as d3d12_xs sees it: a layout snapshot
// of every struct that crosses the DLL boundary (a change that moves a field fails to compile
// here, and must bump XSH_ABI_VERSION), and the rules that keep older callers safe: an ABI 12
// caller's xsh_rdna_options size selects the ABI 12 texture stride and refuses 3D pairs, and
// xsh_describe_texture never writes past the ABI 12 xsh_texture_view.
#include <shader/rdna_compute_regs.hpp>
#include <shader/shader_c.h>

#include <cstddef>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>
#include <sstream>
#include <vulkan/vulkan_core.h>

#include "rdna_test_util.hpp"

// Layout snapshot, ABI 13 (x86-64 and the MinGW-w64 PE build: LLP64 differs only in `long`,
// which the ABI does not use).
static_assert(XSH_ABI_VERSION == 13u);
static_assert(sizeof(xsh_rdna_options) == 72 && offsetof(xsh_rdna_options, wave_size) == 16 &&
              offsetof(xsh_rdna_options, tgid_sgpr) == 28 &&
              offsetof(xsh_rdna_options, local_size) == 40 &&
              offsetof(xsh_rdna_options, local_id_vgprs) == 52 &&
              offsetof(xsh_rdna_options, va_table_spec_id) == 56 &&
              offsetof(xsh_rdna_options, param_copies) == 60 &&
              offsetof(xsh_rdna_options, tg_size_sgpr) == 64 &&
              offsetof(xsh_rdna_options, lds_bytes) == 68);
static_assert(XSH_RDNA_OPTIONS_SIZE_12 == 64);
static_assert(sizeof(xsh_rdna_node) == 24);
static_assert(sizeof(xsh_rdna_texture) == 56 && offsetof(xsh_rdna_texture, sampler) == 32 &&
              offsetof(xsh_rdna_texture, arrayed) == 48 && offsetof(xsh_rdna_texture, dim) == 52);
static_assert(sizeof(xsh_rdna_result) == 112 && offsetof(xsh_rdna_result, stage) == 40 &&
              offsetof(xsh_rdna_result, textures) == 80 && offsetof(xsh_rdna_result, nodes) == 96 &&
              offsetof(xsh_rdna_result, user_sgpr_reads) == 104 &&
              offsetof(xsh_rdna_result, flat_copies) == 108);
static_assert(sizeof(xsh_texture_view) == 64 && offsetof(xsh_texture_view, swizzle) == 24 &&
              offsetof(xsh_texture_view, levels) == 40 && offsetof(xsh_texture_view, layers) == 44 &&
              offsetof(xsh_texture_view, arrayed) == 48 && offsetof(xsh_texture_view, depth) == 52 &&
              offsetof(xsh_texture_view, view_type) == 56);
static_assert(XSH_TEXTURE_VIEW_SIZE_12 == 56);
static_assert(sizeof(xsh_sampler_state) == 44);

namespace {

std::array<uint32_t, 8> tsharp_3d() { // 3D 16x8x7 RGBA8 UNORM, linear
    std::array<uint32_t, 8> t{};
    t[0] = 0x12345600u >> 8;
    t[1] = (56u << 20) | ((15u & 3) << 30);
    t[2] = (15u >> 2) | (7u << 14) | (1u << 31);
    t[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (10u << 28);
    t[4] = 6; // depth - 1
    return t;
}

std::optional<std::vector<uint32_t>> fixture(const char* name) {
    std::ifstream f(std::string(RDNA_PROGRAMS_DIR) + "/" + name);
    REQUIRE(f.good());
    std::stringstream s;
    s << f.rdbuf();
    return rdna_test::assemble(s.str());
}

xsh_rdna_options compute_options(uint32_t size) {
    xsh_rdna_options o{};
    o.size = size;
    o.stage = XSH_RDNA_COMPUTE;
    o.user_sgprs = 2;
    o.wave_size = 64;
    o.tgid_sgpr[0] = 2;
    o.tgid_sgpr[1] = 3;
    o.tgid_sgpr[2] = 4;
    o.local_size[0] = 8;
    o.local_size[1] = 6;
    o.local_size[2] = 1;
    o.local_id_vgprs = 2;
    o.tg_size_sgpr = -1;
    return o;
}

bool has_dim3d_image(const xsh_rdna_result* r) { // OpTypeImage (25) with Dim3D (2)
    const uint32_t* w = r->base.words;
    for (uint64_t i = 5; i < r->base.word_count;) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (n == 0)
            return false;
        if (op == 25 && n > 3 && w[i + 3] == 2)
            return true;
        i += n;
    }
    return false;
}

} // namespace

TEST_CASE("shader C ABI: version 13") {
    CHECK(xsh_abi_version() == 13u);
}

TEST_CASE("shader C ABI: xsh_describe_texture keeps the ABI 12 extent; _sized gives 3D views") {
    const auto t3 = tsharp_3d();
    // An ABI 12 caller's struct followed by a guard: xsh_describe_texture writes no byte of it.
    struct {
        unsigned char view[XSH_TEXTURE_VIEW_SIZE_12];
        unsigned char guard[16];
    } old{};
    std::memset(&old, 0xa5, sizeof old);
    auto t2 = t3;
    t2[3] = (t2[3] & 0x0fffffffu) | (9u << 28); // the same T# as 2D
    t2[4] = 15;                                // 2D: DEPTH holds pitch - 1
    char msg[200];
    REQUIRE(xsh_describe_texture(t2.data(), reinterpret_cast<xsh_texture_view*>(old.view), msg,
                                 sizeof msg) == XSH_OK);
    for (unsigned char g : old.guard)
        CHECK(g == 0xa5);
    xsh_texture_view v12{};
    std::memcpy(&v12, old.view, sizeof old.view);
    CHECK(v12.width == 16);
    CHECK(v12.height == 8);
    // 3D: refused through the ABI 12 entry point (the caller could not bind a 3D view) ...
    CHECK(xsh_describe_texture(t3.data(), reinterpret_cast<xsh_texture_view*>(old.view), msg,
                               sizeof msg) == XSH_ERROR_UNSUPPORTED);
    CHECK(std::string(msg).find("ABI 13") != std::string::npos);
    CHECK(xsh_describe_texture_sized(t3.data(), reinterpret_cast<xsh_texture_view*>(old.view),
                                     XSH_TEXTURE_VIEW_SIZE_12, msg,
                                     sizeof msg) == XSH_ERROR_UNSUPPORTED);
    for (unsigned char g : old.guard)
        CHECK(g == 0xa5);
    // ... and described in full with the ABI 13 size.
    xsh_texture_view v{};
    REQUIRE_MESSAGE(xsh_describe_texture_sized(t3.data(), &v, sizeof v, msg, sizeof msg) == XSH_OK,
                    msg);
    CHECK(v.address == 0x12345600u);
    CHECK(v.format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(v.width == 16);
    CHECK(v.height == 8);
    CHECK(v.depth == 7);
    CHECK(v.view_type == VK_IMAGE_VIEW_TYPE_3D);
    CHECK(v.layers == 1);
    CHECK(v.arrayed == 0);
    REQUIRE(xsh_describe_texture_sized(t2.data(), &v, sizeof v, msg, sizeof msg) == XSH_OK);
    CHECK(v.depth == 1);
    CHECK(v.view_type == VK_IMAGE_VIEW_TYPE_2D);
    // Any other size is an argument error (control: the size is really checked).
    CHECK(xsh_describe_texture_sized(t3.data(), &v, sizeof v - 4, msg, sizeof msg) ==
          XSH_ERROR_ARGUMENT);
}

TEST_CASE("shader C ABI: 3D texture pairs (xsh_rdna_texture.dim) and the ABI 12 texture stride") {
    auto w = fixture("sample3d.s");
    if (!w)
        return;
    const size_t bytes = w->size() * 4;
    // ABI 13: one pair, dim 3D, and the SPIR-V samples a Dim3D image.
    xsh_rdna_options o = compute_options(sizeof(xsh_rdna_options));
    xsh_rdna_result* r = xsh_translate_rdna(w->data(), bytes, &o);
    REQUIRE(r != nullptr);
    REQUIRE_MESSAGE(r->base.status == XSH_OK, r->base.message);
    REQUIRE(r->texture_count == 1);
    CHECK(r->textures[0].dim == 2);
    CHECK(r->textures[0].arrayed == 0);
    CHECK(has_dim3d_image(r));
    xsh_rdna_result_free(r);
    // ABI 12 caller: refused, since it would bind a 2D view to a Dim3D binding.
    o = compute_options(XSH_RDNA_OPTIONS_SIZE_12);
    r = xsh_translate_rdna(w->data(), bytes, &o);
    REQUIRE(r != nullptr);
    CHECK(r->base.status == XSH_ERROR_TRANSLATION);
    CHECK(std::string(r->base.message).find("MIMG dim 2") != std::string::npos);
    xsh_rdna_result_free(r);
    // Other sizes: argument errors.
    o = compute_options(sizeof(xsh_rdna_options) + 4);
    r = xsh_translate_rdna(w->data(), bytes, &o);
    REQUIRE(r != nullptr);
    CHECK(r->base.status == XSH_ERROR_ARGUMENT);
    xsh_rdna_result_free(r);

    // Two 2D pairs: an ABI 12 caller reads them with its 52-byte stride, an ABI 13 caller with 56.
    auto two = rdna_test::assemble(R"(
  s_load_dwordx8 s[8:15], s[0:1], 0x100
  s_load_dwordx4 s[16:19], s[0:1], 0x160
  s_load_dwordx8 s[20:27], s[0:1], 0x200
  s_waitcnt lgkmcnt(0)
  image_sample_lz v[4:7], v[2:3], s[8:15], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D
  image_sample_lz v[8:11], v[2:4], s[20:27], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D_ARRAY
  s_endpgm
)");
    REQUIRE(two.has_value());
    const size_t two_bytes = two->size() * 4;
    o = compute_options(sizeof(xsh_rdna_options));
    xsh_rdna_result* r13 = xsh_translate_rdna(two->data(), two_bytes, &o);
    o = compute_options(XSH_RDNA_OPTIONS_SIZE_12);
    xsh_rdna_result* r12 = xsh_translate_rdna(two->data(), two_bytes, &o);
    REQUIRE((r13 != nullptr && r12 != nullptr));
    REQUIRE_MESSAGE(r13->base.status == XSH_OK, r13->base.message);
    REQUIRE_MESSAGE(r12->base.status == XSH_OK, r12->base.message);
    REQUIRE(r13->texture_count == 2);
    REQUIRE(r12->texture_count == 2);
    CHECK(r13->textures[0].dim == 1);
    CHECK(r13->textures[1].dim == 5);
    CHECK(r13->textures[1].arrayed == 1);
    const auto* b12 = reinterpret_cast<const unsigned char*>(r12->textures);
    for (int i = 0; i < 2; ++i) { // the ABI 12 array: 52-byte elements, no dim
        CHECK(std::memcmp(b12 + 52 * i, &r13->textures[i], 52) == 0);
    }
    // Control: reading the ABI 12 array with the ABI 13 stride does not give the second pair.
    CHECK(std::memcmp(b12 + 56, &r13->textures[1], 52) != 0);
    xsh_rdna_result_free(r13);
    xsh_rdna_result_free(r12);
}

TEST_CASE("shader C ABI: compute LDS and the thread-group word through xsh_rdna_options") {
    auto w = fixture("lds_w32.s");
    if (!w)
        return;
    xsh_rdna_options o = compute_options(sizeof(xsh_rdna_options));
    o.wave_size = 32;
    o.local_size[0] = 8;
    o.local_size[1] = 5;
    o.local_size[2] = 2;
    o.local_id_vgprs = 3;
    o.tgid_sgpr[1] = o.tgid_sgpr[2] = -1;
    o.tg_size_sgpr = 5;
    o.lds_bytes = 1024;
    xsh_rdna_result* r = xsh_translate_rdna(w->data(), w->size() * 4, &o);
    REQUIRE(r != nullptr);
    CHECK_MESSAGE(r->base.status == XSH_OK, r->base.message);
    xsh_rdna_result_free(r);
    // Control: an ABI 12 caller has no LDS to give, so ds_* is refused.
    o.size = XSH_RDNA_OPTIONS_SIZE_12;
    r = xsh_translate_rdna(w->data(), w->size() * 4, &o);
    REQUIRE(r != nullptr);
    CHECK(r->base.status == XSH_ERROR_TRANSLATION);
    CHECK(std::string(r->base.message).find("lds_bytes") != std::string::npos);
    xsh_rdna_result_free(r);
}

TEST_CASE("shader C ABI: compute register blob gives wave size and LDS bytes") {
    uint32_t blob[7] = {0x4005cf00u, 0x6c090102u, 0, 8u | (5u << 16), 2u | (1u << 20), 0, 0};
    blob[6] = (2u << 1) | (1u << 7) | (1u << 10) | (2u << 11) | (2u << 15); // LDS_SIZE 2
    xsh_rdna_compute_regs regs{};
    REQUIRE(xsh_rdna_decode_compute_regs(blob, sizeof blob, &regs) == 1);
    CHECK(regs.wave_size == 32);
    CHECK(regs.lds_bytes == 1024);
    CHECK(regs.tgid_sgpr[0] == 2);
    CHECK(regs.tg_size_sgpr == 3);
    blob[4] &= ~(1u << 20);
    REQUIRE(xsh_rdna_decode_compute_regs(blob, sizeof blob, &regs) == 1);
    CHECK(regs.wave_size == 64);
}
