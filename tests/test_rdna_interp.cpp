// RDNA2 CPU reference interpreter (libs/shader/src/rdna/interp.*) on programs assembled by
// llvm-mc, against closed-form expectations. These programs are also the GPU execution tests'
// programs (tests/gpu/rdna_exec), so interpreter and translated SPIR-V are compared on them.
#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../libs/shader/src/rdna/interp.hpp"
#include "rdna_test_util.hpp"

using namespace shader::rdna;

namespace {

constexpr uint64_t kBase = 0x10000000;

struct Buffer {
    std::vector<uint8_t> bytes;
    Memory memory() {
        return Memory{[this](uint64_t a, void* out, uint32_t n) {
                          if (a < kBase || a + n > kBase + bytes.size())
                              return false;
                          std::memcpy(out, bytes.data() + (a - kBase), n);
                          return true;
                      },
                      [this](uint64_t a, const void* in, uint32_t n) {
                          if (a < kBase || a + n > kBase + bytes.size())
                              return false;
                          std::memcpy(bytes.data() + (a - kBase), in, n);
                          return true;
                      },
                      {},
                      {}};
    }
    uint32_t dword(size_t i) const {
        uint32_t v;
        std::memcpy(&v, bytes.data() + i * 4, 4);
        return v;
    }
    void set(size_t i, uint32_t v) { std::memcpy(bytes.data() + i * 4, &v, 4); }
};

// A fresh wave: s[0:1] = buffer address, v0 = lane id, EXEC = all lanes.
Wave fresh() {
    Wave w;
    w.s[0] = static_cast<uint32_t>(kBase);
    w.s[1] = static_cast<uint32_t>(kBase >> 32);
    w.s[op::kExecLo] = 0xffffffffu;
    for (unsigned l = 0; l < w.lanes; ++l)
        w.v[0][l] = l;
    return w;
}

std::optional<std::vector<Inst>> program(const char* text, bool wave64 = false) {
    auto words = rdna_test::assemble(text, wave64);
    if (!words)
        return std::nullopt;
    auto d = decode(*words);
    REQUIRE(d.has_value());
    return *d;
}

} // namespace

// Programs shared with the GPU execution test (tests/gpu/rdna_exec/*.s).
std::string program_text(const char* file) {
    std::ifstream f(std::string(RDNA_PROGRAMS_DIR) + "/" + file);
    REQUIRE_MESSAGE(f.good(), "program not found: " << file);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

TEST_CASE("rdna interp: EXEC masking, lane compare, scalar loop, global stores") {
    auto p = program(program_text("exec_mask.s").c_str());
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Buffer buf{std::vector<uint8_t>(256, 0xcd)};
    Wave w = fresh();
    auto r = run(*p, w, buf.memory());
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    for (unsigned l = 0; l < 32; ++l)
        CHECK(buf.dword(l) == (l < 16 ? l * 3 + 7 : 100u));
    CHECK(buf.dword(32) == 55u);
    CHECK(w.s[op::kExecLo] == 1u);
}

TEST_CASE("rdna interp: scalar and global loads, floats with VOP3 modifiers, cndmask") {
    auto p = program(program_text("loads_floats.s").c_str());
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    // [0]: pointer to [64] (data: 64 + 2 * lane), out at data + 128 and data + 256
    Buffer buf{std::vector<uint8_t>(1024, 0)};
    const uint64_t data = kBase + 256;
    buf.set(0, static_cast<uint32_t>(data));
    buf.set(1, static_cast<uint32_t>(data >> 32));
    for (unsigned l = 0; l < 32; ++l)
        buf.set(64 + l, 2 * l);
    Wave w = fresh();
    auto r = run(*p, w, buf.memory());
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    for (unsigned l = 0; l < 32; ++l) {
        const float half = static_cast<float>(2 * l) * 0.5f; // = l
        CHECK(buf.dword(64 + 32 + l) == (half > 4.0f ? l : 0u));
        float z;
        const uint32_t bits = buf.dword(64 + 64 + l);
        std::memcpy(&z, &bits, 4);
        CHECK(z == 0.0f); // clamp(-x + |x|) = 0 for x >= 0
    }
}

TEST_CASE("rdna interp: wave64 masks, saveexec_b64, readlane from the upper half, wqm, bcnt") {
    auto p = program(program_text("wave64.s").c_str(), true);
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Buffer buf{std::vector<uint8_t>(512, 0xcd)};
    Wave w = fresh();
    w.lanes = 64;
    w.s[op::kExecHi] = 0xffffffffu;
    for (unsigned l = 0; l < 64; ++l)
        w.v[0][l] = l;
    auto r = run(*p, w, buf.memory());
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    for (unsigned l = 0; l < 64; ++l)
        CHECK(buf.dword(l) == (l < 40 ? l * 5 : 1000u));
    CHECK(buf.dword(64) == 180u);
    CHECK(buf.dword(65) == 20u);
    CHECK(buf.dword(66) == 40u);
    CHECK(buf.dword(67) == 0x00000f0fu);
    CHECK(buf.dword(68) == 0x000000ffu); // 0x12: bits 1 and 4, quads 0 and 1
}

TEST_CASE("rdna interp: unsupported instructions stop with their name") {
    auto p = program("s_movrels_b32 s0, s1\ns_endpgm\n");
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Buffer buf{std::vector<uint8_t>(16, 0)};
    Wave w = fresh();
    auto r = run(*p, w, buf.memory());
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().message.find("s_movrels_b32") != std::string::npos);
}

#include <filesystem>
#include <fstream>

#include "../libs/shader/src/rdna/translate.hpp"

TEST_CASE("rdna translate: the shared program translates to valid SPIR-V (spirv-val, Vulkan 1.2)") {
    auto p = program(program_text("exec_mask.s").c_str());
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    ComputeOptions o;
    o.user_sgprs = 2;
    auto spv = translate_compute(*p, o);
    REQUIRE_MESSAGE(spv.has_value(), (spv ? "" : spv.error()));
    namespace fs = std::filesystem;
    const fs::path f = fs::temp_directory_path() / ("rdna-" + std::to_string(::getpid()) + ".spv");
    {
        std::ofstream o2(f, std::ios::binary);
        o2.write(reinterpret_cast<const char*>(spv->data()),
                 static_cast<std::streamsize>(spv->size() * 4));
    }
    const std::vector<std::string> argv{"spirv-val", "--target-env", "vulkan1.2", f.string()};
    auto r = harness::process::run_capture(argv, std::chrono::seconds(60));
    fs::remove(f);
    if (!r) {
        MESSAGE("spirv-val not available: skipped");
        return;
    }
    CHECK_MESSAGE(r->exit_code == 0, r->out);
}

TEST_CASE("rdna translate: unsupported instructions fail translation with their name") {
    auto p = program("s_movrels_b32 s0, s1\ns_endpgm\n");
    if (!p)
        return;
    auto spv = translate_compute(*p, ComputeOptions{});
    REQUIRE_FALSE(spv.has_value());
    CHECK(spv.error().find("s_movrels_b32") != std::string::npos);
}

TEST_CASE(
    "rdna translate: wave64 graphics programs that observe lanes 32..63 are refused by name") {
    auto bcnt =
        program("s_bcnt1_i32_b64 s4, exec\nexp mrt0 v0, v0, v0, v0 done vm\ns_endpgm\n", true);
    auto lane40 =
        program("v_readlane_b32 s4, v1, 40\nexp mrt0 v0, v0, v0, v0 done vm\ns_endpgm\n", true);
    auto lane3 = program(
        "v_readlane_b32 s4, v1, 3\nv_mov_b32 v0, s4\nexp mrt0 v0, v0, v0, v0 done vm\ns_endpgm\n",
        true);
    if (!bcnt || !lane40 || !lane3) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    ComputeOptions o;
    o.stage = Stage::fragment;
    o.wave_size = 64;
    auto a = translate_stage(*bcnt, o);
    REQUIRE_FALSE(a.has_value());
    CHECK(a.error().find("s_bcnt1_i32_b64") != std::string::npos);
    auto b = translate_stage(*lane40, o);
    REQUIRE_FALSE(b.has_value());
    CHECK(b.error().find("v_readlane_b32") != std::string::npos);
    auto c = translate_stage(*lane3, o);
    CHECK_MESSAGE(c.has_value(), (c ? "" : c.error()));
}

TEST_CASE("rdna translate: interpolation outside the supported pair pattern is refused") {
    auto bad = program("v_interp_p1_f32 v2, v4, attr0.x\nv_interp_p2_f32 v2, v1, attr0.x\nexp mrt0 "
                       "v2, v2, v2, v2 done vm\ns_endpgm\n",
                       true);
    if (!bad)
        return;
    ComputeOptions o;
    o.stage = Stage::fragment;
    o.wave_size = 64;
    auto r = translate_stage(*bad, o);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().find("barycentric") != std::string::npos);
}

TEST_CASE("rdna translate: flat reads between a p1 and its p2 are no use of the p1 result") {
    // The shape of the title's f39fabe063eda276 (boot s14): v_interp_mov with P0 (VSRC field 2)
    // between p1 v2 and p2 v2. The P0 selector was taken for a read of v2 and the program refused.
    auto ok = program("s_mov_b32 m0, s12\n"
                      "v_interp_p1_f32 v2, v0, attr0.x\n"
                      "v_interp_mov_f32 v3, p0, attr1.y\n"
                      "v_interp_mov_f32 v4, p0, attr1.z\n"
                      "v_interp_p2_f32 v2, v1, attr0.x\n"
                      "exp mrt0 v2, v3, v4, v2 done vm\ns_endpgm\n",
                      true);
    // Control: a real read of the p1 result before its p2 stays refused.
    auto bad = program("s_mov_b32 m0, s12\n"
                       "v_interp_p1_f32 v2, v0, attr0.x\n"
                       "v_add_f32 v3, v2, v2\n"
                       "v_interp_p2_f32 v2, v1, attr0.x\n"
                       "exp mrt0 v2, v3, v3, v2 done vm\ns_endpgm\n",
                       true);
    if (!ok || !bad) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    ComputeOptions o;
    o.stage = Stage::fragment;
    o.wave_size = 64;
    auto r = translate_stage(*ok, o);
    CHECK_MESSAGE(r.has_value(), (r ? "" : r.error()));
    auto b = translate_stage(*bad, o);
    REQUIRE_FALSE(b.has_value());
    CHECK(b.error().find("used before its p2") != std::string::npos);
}

TEST_CASE("rdna interp: v_cvt_pkrtz_f16_f32 rounds toward zero (independent expected values)") {
    // Expected words computed independently with exact rationals (largest f16 <= |x|):
    // (+Inf, NaN), (-0, 65519), (65504, 2^-24), (2^-25, -65535.99).
    auto p = program(
        "v_mov_b32 v8, 0x7f800000\nv_mov_b32 v9, 0x7fc00000\nv_cvt_pkrtz_f16_f32 v0, v8, v9\n"
        "v_mov_b32 v8, 0x80000000\nv_mov_b32 v9, 0x477fef00\nv_cvt_pkrtz_f16_f32 v1, v8, v9\n"
        "v_mov_b32 v8, 0x477fe000\nv_mov_b32 v9, 0x33800000\nv_cvt_pkrtz_f16_f32 v2, v8, v9\n"
        "v_mov_b32 v8, 0x33000000\nv_mov_b32 v9, 0xc77fffff\nv_cvt_pkrtz_f16_f32 v3, v8, v9\n"
        "s_endpgm\n");
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Buffer buf;
    Wave w;
    w.s[op::kExecLo] = 1;
    auto r = run(*p, w, buf.memory());
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    CHECK(w.v[0][0] == 0x7e007c00u);
    CHECK(w.v[1][0] == 0x7bff8000u);
    CHECK(w.v[2][0] == 0x00017bffu);
    CHECK(w.v[3][0] == 0xfbff0000u);
}

// VOP3P v_fma_mix_f32 / mixlo_f16 / mixhi_f16: expectations computed here with std::fma and the
// compiler's own float -> _Float16 conversion (round to nearest even), independent of both the
// interpreter's search-based rounding and the translator's integer arithmetic. Inputs cover
// normal, denormal, overflow-adjacent and tie cases.
TEST_CASE("rdna interp: v_fma_mix (f32 and f16 sources, mixlo / mixhi keep the other half)") {
    auto p = program(R"(
  v_fma_mix_f32 v5, v1, v2, v3
  v_fma_mixlo_f16 v6, v1, v2, v3
  v_fma_mixhi_f16 v7, v1, v2, v3
  v_fma_mix_f32 v8, v4, v2, v3 op_sel_hi:[1,0,0]
  v_fma_mix_f32 v9, v4, v2, v3 op_sel:[1,0,0] op_sel_hi:[1,0,0]
  v_fma_mixlo_f16 v10, -v1, |v2|, v3
  s_endpgm
)");
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Wave w = fresh();
    uint32_t seed = 12345;
    auto rnd = [&] {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    };
    float a[32], b[32], c[32];
    for (unsigned l = 0; l < 32; ++l) {
        // scale spans 2^-30 .. 2^17: results fall in f16 denormal, normal and overflow ranges
        const float scale = std::ldexp(1.0f, static_cast<int>(rnd() % 48) - 30);
        a[l] = (static_cast<float>(rnd() % 2001) - 1000.0f) / 997.0f * scale;
        b[l] = (static_cast<float>(rnd() % 2001) - 1000.0f) / 991.0f;
        c[l] = (static_cast<float>(rnd() % 2001) - 1000.0f) / 983.0f * scale * 0.5f;
    }
    // Lanes 0..3: exact ties and the overflow boundary.
    a[0] = 1.0f + std::ldexp(1.0f, -11), b[0] = 1.0f, c[0] = 0.0f;       // tie, mantissa even
    a[1] = 1.0f + 3 * std::ldexp(1.0f, -11), b[1] = 1.0f, c[1] = 0.0f;   // tie, mantissa odd
    a[2] = 65520.0f, b[2] = 1.0f, c[2] = 0.0f;                           // rounds to infinity
    a[3] = 65519.0f, b[3] = 1.0f, c[3] = 0.0f;                           // rounds to 65504
    auto bits = [](float x) {
        uint32_t u;
        std::memcpy(&u, &x, 4);
        return u;
    };
    auto h16 = [](float x) {
        const _Float16 h = static_cast<_Float16>(x);
        uint16_t u;
        std::memcpy(&u, &h, 2);
        return static_cast<uint32_t>(u);
    };
    auto from16 = [](uint32_t u) {
        const uint16_t u16 = static_cast<uint16_t>(u);
        _Float16 h;
        std::memcpy(&h, &u16, 2);
        return static_cast<float>(h);
    };
    for (unsigned l = 0; l < 32; ++l) {
        w.v[1][l] = bits(a[l]);
        w.v[2][l] = bits(b[l]);
        w.v[3][l] = bits(c[l]);
        w.v[4][l] = (h16(a[l] * 0.5f) << 16) | h16(a[l]); // f16 pair: low a, high a / 2
        w.v[6][l] = 0xbeef0000u;
        w.v[7][l] = 0x0000cafeu;
        w.v[10][l] = 0x1234abcdu;
    }
    Buffer buf{std::vector<uint8_t>(64, 0)};
    auto r = run(*p, w, buf.memory());
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    for (unsigned l = 0; l < 32; ++l) {
        const float fma = std::fma(a[l], b[l], c[l]);
        CHECK(w.v[5][l] == bits(fma));
        CHECK(w.v[6][l] == (0xbeef0000u | h16(fma)));
        CHECK(w.v[7][l] == (0x0000cafeu | (h16(fma) << 16)));
        const float lo = from16(w.v[4][l]), hi = from16(w.v[4][l] >> 16);
        CHECK(w.v[8][l] == bits(std::fma(lo, b[l], c[l])));
        CHECK(w.v[9][l] == bits(std::fma(hi, b[l], c[l])));
        // -v1 negates a; |v2| takes the absolute value of b (both f32 sources)
        CHECK(w.v[10][l] == ((0x1234abcdu & 0xffff0000u) | h16(std::fma(-a[l], std::fabs(b[l]), c[l]))));
    }
}

// MTBUF typed loads against closed-form values (hand-computed from the ISA guide's conversion
// rules): UNORM x / 255, SNORM max(x / 127, -1), UINT / SINT integers, missing components 0 and
// the fourth 1, dst_sel, out-of-range records read 0, and any byte alignment.
TEST_CASE("rdna interp: tbuffer_load_format (8-bit formats, defaults, dst_sel, range)") {
    auto p = program(R"(
  tbuffer_load_format_xyzw v[4:7], v1, s[4:7], 0 format:[BUF_FMT_8_8_8_8_UNORM] idxen
  tbuffer_load_format_xyzw v[8:11], v1, s[4:7], 0 format:[BUF_FMT_8_8_8_8_SNORM] idxen offset:1
  tbuffer_load_format_xyzw v[12:15], v1, s[4:7], 0 format:[BUF_FMT_8_SINT] idxen offset:3
  tbuffer_load_format_xyz v[16:18], v1, s[4:7], 0 format:[BUF_FMT_8_8_UINT] idxen offset:2
  s_endpgm
)");
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    // Record r (stride 8, 2 records): bytes r*8 + {0x00, 0x80, 0xff, 0x7f, 0x01, 0xfe, 0x40, 0xc0}
    Buffer buf{std::vector<uint8_t>(32, 0)};
    const uint8_t rec[8] = {0x00, 0x80, 0xff, 0x7f, 0x01, 0xfe, 0x40, 0xc0};
    for (unsigned r = 0; r < 2; ++r)
        for (unsigned b = 0; b < 8; ++b)
            buf.bytes[r * 8 + b] = rec[b];
    Wave w = fresh();
    w.s[4] = static_cast<uint32_t>(kBase);
    w.s[5] = static_cast<uint32_t>(kBase >> 32) | (8u << 16); // stride 8
    w.s[6] = 2;                                               // 2 records
    w.s[7] = 0xfac;                                           // dst_sel X Y Z W
    for (unsigned l = 0; l < 32; ++l)
        w.v[1][l] = l; // lanes 0, 1 in range; 2.. out of range
    auto r = run(*p, w, buf.memory());
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    // The reference converts as x * (1 / max) with the reciprocal rounded to f32 (the GPU path
    // does the same; a division would leave its rounding unspecified), so a result may differ
    // from the exact quotient by one ulp: the expectations are matched within 1 ulp.
    auto near = [](uint32_t got, float want) {
        uint32_t u;
        std::memcpy(&u, &want, 4);
        return got == u || got + 1 == u || got == u + 1;
    };
    for (unsigned l = 0; l < 2; ++l) {
        // 8_8_8_8_UNORM: bytes 0..3
        CHECK(near(w.v[4][l], 0.0f));
        CHECK(near(w.v[5][l], 128.0f / 255.0f));
        CHECK(near(w.v[6][l], 1.0f));
        CHECK(near(w.v[7][l], 127.0f / 255.0f));
        // 8_8_8_8_SNORM at offset 1: 0x80 = -128 -> -1 (clamped), 0xff = -1 -> -1/127, 0x7f -> 1,
        // 0x01 -> 1/127
        CHECK(near(w.v[8][l], -1.0f));
        CHECK(near(w.v[9][l], -1.0f / 127.0f));
        CHECK(near(w.v[10][l], 1.0f));
        CHECK(near(w.v[11][l], 1.0f / 127.0f));
        // 8_SINT at offset 3 (0x7f = 127): x = 127, y = z = 0, w = integer 1
        CHECK(w.v[12][l] == 127u);
        CHECK(w.v[13][l] == 0u);
        CHECK(w.v[14][l] == 0u);
        CHECK(w.v[15][l] == 1u);
        // 8_8_UINT at offset 2: 0xff, 0x7f, then z = 0
        CHECK(w.v[16][l] == 0xffu);
        CHECK(w.v[17][l] == 0x7fu);
        CHECK(w.v[18][l] == 0u);
    }
    for (unsigned l = 2; l < 32; ++l) // out of range records read 0 in every component
        for (unsigned reg : {4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 15u, 16u, 17u})
            CHECK(w.v[reg][l] == 0u);
}

// s_buffer_load range: num_records counts bytes when the V# stride is 0 and elements of `stride`
// bytes otherwise (the title's constant buffer V# has stride 16 and 6 records for 96 bytes, and its
// pixel shaders read at offset 0x20). The same words with stride 0 make offset 0x20 out of range.
TEST_CASE("rdna interp: s_buffer_load range with and without a stride") {
    auto p = program(R"(
  s_buffer_load_dwordx4 s[8:11], s[4:7], 0x20
  s_buffer_load_dword s12, s[4:7], 0x5c
  s_buffer_load_dword s13, s[4:7], 0x60
  s_endpgm
)");
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Buffer buf{std::vector<uint8_t>(128, 0)};
    for (unsigned i = 0; i < 32; ++i)
        buf.set(i, 0x1000 + i);
    for (unsigned stride : {16u, 0u}) {
        Wave w = fresh();
        w.s[4] = static_cast<uint32_t>(kBase);
        w.s[5] = static_cast<uint32_t>(kBase >> 32) | (stride << 16);
        w.s[6] = 6; // 96 bytes with stride 16, 6 bytes without
        w.s[7] = 0;
        auto r = run(*p, w, buf.memory());
        REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
        if (stride != 0) {
            CHECK(w.s[8] == 0x1008u);  // offset 0x20 = dword 8
            CHECK(w.s[11] == 0x100bu);
            CHECK(w.s[12] == 0x1017u); // last dword (offset 0x5c) inside
            CHECK(w.s[13] == 0u);      // offset 0x60 is past 96 bytes
        } else {
            CHECK(w.s[8] == 0u);
            CHECK(w.s[12] == 0u);
        }
    }
}

// Closed-form values (from the ISA descriptions, computed by hand) for the ops the title uses most:
// fmamk / fmaak literals, SDWA byte and word selection with sign extension and preserve, negated
// and unordered compares on NaN, the 64-bit shift, fract, ubyte conversion, med3.
TEST_CASE("rdna interp: fmamk, SDWA, negated compares, 64-bit shift, fract, med3 (closed form)") {
    auto p = program(R"(
  v_fmamk_f32 v4, v1, 0x40000000, v2
  v_fmaak_f32 v5, v1, v2, 0x3f800000
  v_cvt_f32_i32_sdwa v6, sext(v3) dst_sel:DWORD dst_unused:UNUSED_PAD src0_sel:BYTE_1
  v_mov_b32 v7, 0x11223344
  v_and_b32_sdwa v7, v3, v3 dst_sel:BYTE_2 dst_unused:UNUSED_PRESERVE src0_sel:BYTE_0 src1_sel:BYTE_0
  v_cmp_nge_f32 vcc_lo, v1, v8
  v_cndmask_b32_e64 v9, 0, 1, vcc_lo
  v_cmp_u_f32 vcc_lo, v1, v8
  v_cndmask_b32_e64 v10, 0, 1, vcc_lo
  v_cmp_nge_f32 vcc_lo, v1, v2
  v_cndmask_b32_e64 v11, 0, 1, vcc_lo
  v_lshrrev_b64 v[12:13], 36, v[14:15]
  v_fract_f32 v16, -0.25
  v_cvt_f32_ubyte3 v17, v3
  v_med3_f32 v18, v1, v2, 0.5
  s_endpgm
)");
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Wave w = fresh();
    auto fb = [](float x) {
        uint32_t u;
        std::memcpy(&u, &x, 4);
        return u;
    };
    for (unsigned l = 0; l < 32; ++l) {
        w.v[1][l] = fb(3.0f);
        w.v[2][l] = fb(0.25f);
        w.v[3][l] = 0x80f0a5c3u;         // bytes c3, a5, f0, 80
        w.v[8][l] = 0x7fc00000u;         // NaN
        w.v[14][l] = 0x89abcdefu;
        w.v[15][l] = 0x01234567u;
    }
    Buffer buf{std::vector<uint8_t>(64, 0)};
    auto r = run(*p, w, buf.memory());
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    for (unsigned l = 0; l < 32; ++l) {
        CHECK(w.v[4][l] == fb(6.25f));                  // 3 * 2 + 0.25
        CHECK(w.v[5][l] == fb(1.75f));                  // 3 * 0.25 + 1
        CHECK(w.v[6][l] == fb(-91.0f));                 // byte 1 = 0xa5 = -91 sign-extended
        CHECK(w.v[7][l] == 0x11c33344u);                // byte 2 <- 0xc3 & 0xc3, rest preserved
        CHECK(w.v[9][l] == 1u);                         // !(3 >= NaN)
        CHECK(w.v[10][l] == 1u);                        // unordered
        CHECK(w.v[11][l] == 0u);                        // 3 >= 0.25
        CHECK(w.v[12][l] == 0x00123456u);               // 0x0123456789abcdef >> 36
        CHECK(w.v[13][l] == 0u);
        CHECK(w.v[16][l] == fb(0.75f));                 // -0.25 - floor(-0.25)
        CHECK(w.v[17][l] == fb(128.0f));                // byte 3 = 0x80
        CHECK(w.v[18][l] == fb(0.5f));                  // median of 3, 0.25, 0.5
    }
}

TEST_CASE("rdna translate: user SGPRs read before written (root-argument checks of the draw path)") {
    using shader::rdna::user_sgpr_reads;
    // The title's VS efc741a5: s8 (table) and s[0:1] (vertex table), s2 (base vertex); s9 is
    // written before its read by the s_load.
    auto vs = program("s_mov_b32 s9, 0\ns_mov_b64 s[12:13], s[0:1]\ns_load_dwordx4 s[8:11], s[8:9], 0x0\n"
                      "v_add_nc_u32 v0, s2, v0\ns_endpgm\n");
    // The title's PS c4ec50ad: s9 only feeds M0 through s10; s8 is the table.
    auto ps = program("s_mov_b32 s10, s9\ns_mov_b32 s9, 0\ns_load_dwordx4 s[20:23], s[8:9], 0x0\n"
                      "s_mov_b32 m0, s10\ns_endpgm\n");
    // The fixtures' and the title's shape: s10 copies s9 for M0, then s[8:11] is reloaded and the
    // new s9 / s10 are read: s9's first value only fed M0.
    auto reuse = program("s_mov_b32 s10, s9\ns_mov_b32 s9, 0\ns_load_dwordx4 s[20:23], s[8:9], 0x0\n"
                         "s_mov_b32 m0, s10\ns_buffer_load_dwordx4 s[8:11], s[20:23], 0x0\n"
                         "v_mul_f32 v5, s9, v5\nv_mul_f32 v6, s10, v6\ns_endpgm\n");
    // Control: the copy is read before M0 takes it: s9 is a real input.
    auto used = program("s_mov_b32 s10, s9\nv_mov_b32 v1, s10\ns_mov_b32 m0, s10\ns_endpgm\n");
    // A root constant in s11 read after a branch: the write before it does not shield it.
    auto br = program("s_cbranch_scc1 1\ns_mov_b32 s11, 0\nv_mov_b32 v1, s11\ns_endpgm\n");
    // Control: s11 read in straight-line code, then written.
    auto rw = program("v_mov_b32 v1, s11\ns_mov_b32 s11, 0\ns_endpgm\n");
    if (!vs || !ps || !br || !rw || !reuse || !used) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    CHECK(user_sgpr_reads(*vs) == ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 8)));
    CHECK(user_sgpr_reads(*ps) == (1u << 8));
    CHECK((user_sgpr_reads(*br) & (1u << 11)) != 0);
    CHECK(user_sgpr_reads(*rw) == (1u << 11));
    CHECK(user_sgpr_reads(*reuse) == (1u << 8));
    CHECK(user_sgpr_reads(*used) == (1u << 9));
}

TEST_CASE("rdna translate: image_load / image_store and ds_* read no sampler or s0 (title compute 311b9e5f)") {
    using shader::rdna::user_sgpr_reads;
    // The shape of the title's dispatched 311b9e5f / 69d96b2f: s5 is the table pointer; the T#s
    // come from it; image_load / image_store have SSAMP 0 (no sampler), ds_* no SGPR operand.
    auto st = program("s_mov_b32 s10, s5\ns_mov_b32 s11, 0\ns_load_dwordx8 s[16:23], s[10:11], 0x20\n"
                      "s_waitcnt lgkmcnt(0)\nds_write_b32 v1, v2\n"
                      "image_load v[8:9], v[0:1], s[16:23] dmask:0x3 dim:SQ_RSRC_IMG_2D\n"
                      "image_store v[8:11], v[2:4], s[16:23] dmask:0xf dim:SQ_RSRC_IMG_3D\ns_endpgm\n");
    // Control: a sample reads its S# (here s[0:3], user SGPRs).
    auto sample = program("s_mov_b32 s10, s5\ns_mov_b32 s11, 0\ns_load_dwordx8 s[16:23], s[10:11], 0x20\n"
                          "s_waitcnt lgkmcnt(0)\n"
                          "image_sample v[8:11], v[0:1], s[16:23], s[0:3] dmask:0xf dim:SQ_RSRC_IMG_2D\ns_endpgm\n");
    if (!st || !sample) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    CHECK(user_sgpr_reads(*st) == (1u << 5));
    CHECK(user_sgpr_reads(*sample) == ((1u << 5) | 0xfu));
}

TEST_CASE("rdna translate: a write shields reads after it in its basic block (title PS a2f907d8)") {
    using shader::rdna::user_sgpr_reads;
    // a2f907d8: after a branch, s[8:15] is loaded from the table at s[8:9] and sampled in the same
    // block: only s8 (and s9, the table's high half, here written first) is a user input.
    auto same = program("s_mov_b32 s9, 0\ns_cbranch_scc1 1\ns_nop 0\n"
                        "s_load_dwordx8 s[8:15], s[8:9], 0x80\ns_waitcnt lgkmcnt(0)\n"
                        "image_sample_lz v[10:12], v[10:12], s[8:15], s[44:47] dmask:0x7 dim:SQ_RSRC_IMG_3D\n"
                        "s_endpgm\n");
    // Control: the read sits at a branch target, so a path skips the write: s15 is an input.
    auto target = program("s_mov_b32 s9, 0\ns_cbranch_scc1 2\n" // over the 2-dword s_load
                          "s_load_dwordx8 s[8:15], s[8:9], 0x80\n"
                          "v_mov_b32 v1, s15\ns_endpgm\n");
    if (!same || !target) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    CHECK(user_sgpr_reads(*same) == (1u << 8));
    CHECK(user_sgpr_reads(*target) == ((1u << 8) | (1u << 15)));
}

TEST_CASE("rdna translate: an attribute read flat and interpolated uses a flat copy at 16 + n") {
    // The shape of the title's f39fabe063eda276 (boot s14): attr1.x interpolated, attr1.y flat.
    auto ps = program("s_mov_b32 m0, s12\n"
                      "v_interp_p1_f32 v2, v0, attr1.x\n"
                      "v_interp_mov_f32 v3, p0, attr1.y\n"
                      "v_interp_p2_f32 v2, v1, attr1.x\n"
                      "exp mrt0 v2, v3, v2, v3 done vm\ns_endpgm\n",
                      true);
    auto vs = program("exp pos0 v0, v0, v0, v0 done\nexp param1 v1, v1, v1, v1\ns_endpgm\n", true);
    if (!ps || !vs) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    ComputeOptions o;
    o.stage = Stage::fragment;
    o.wave_size = 64;
    auto f = translate_stage(*ps, o);
    REQUIRE_MESSAGE(f.has_value(), (f ? "" : f.error()));
    CHECK(f->io.flat_copies == (1u << 1));
    CHECK(f->io.smooth == (1u << 1));
    CHECK(f->io.flat == (1u << 17));
    ComputeOptions v;
    v.stage = Stage::vertex;
    v.wave_size = 64;
    auto plain = translate_stage(*vs, v);
    REQUIRE_MESSAGE(plain.has_value(), (plain ? "" : plain.error()));
    CHECK(plain->io.params == (1u << 1)); // control: no copy without the option
    v.param_copies = f->io.flat_copies;
    auto copied = translate_stage(*vs, v);
    REQUIRE_MESSAGE(copied.has_value(), (copied ? "" : copied.error()));
    CHECK(copied->io.params == ((1u << 1) | (1u << 17)));
}

TEST_CASE("rdna translate: a pixel program's user SGPRs end at its primitive mask (prim_mask_sgpr)") {
    using shader::rdna::prim_mask_sgpr;
    // The title's shapes (boot s15 corpus): m0 straight from the SGPR after the user SGPRs, or
    // through one copy (PS 290a198e: "s_mov_b32 s8, s17 ... s_mov_b32 m0, s8", 17 user SGPRs).
    auto direct = program("s_mov_b32 m0, s14\nv_interp_p1_f32 v2, v0, attr0.x\ns_endpgm\n", true);
    auto copy13 = program("s_mov_b32 s14, s13\ns_mov_b32 m0, s14\nv_interp_p1_f32 v2, v0, attr0.x\ns_endpgm\n", true);
    auto copy = program("s_mov_b32 s8, s17\ns_mov_b32 s17, 0\ns_mov_b32 m0, s8\n"
                        "v_interp_p1_f32 v2, v0, attr0.x\ns_endpgm\n", true);
    // Controls: the copied SGPR was written before the copy (not an entry value); the source was
    // computed; interpolation before any M0 setup; no M0 setup at all.
    auto rewritten = program("s_mov_b32 s17, 0\ns_mov_b32 s8, s17\ns_mov_b32 m0, s8\n"
                             "v_interp_p1_f32 v2, v0, attr0.x\ns_endpgm\n", true);
    auto computed = program("s_add_u32 s8, s17, 4\ns_mov_b32 m0, s8\nv_interp_p1_f32 v2, v0, attr0.x\n"
                            "s_endpgm\n", true);
    auto late = program("v_interp_p1_f32 v2, v0, attr0.x\ns_mov_b32 m0, s12\ns_endpgm\n", true);
    auto none = program("v_mov_b32 v2, s12\ns_endpgm\n", true);
    if (!direct || !copy13 || !copy || !rewritten || !computed || !late || !none) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    CHECK(prim_mask_sgpr(*direct) == 14);
    CHECK(prim_mask_sgpr(*copy13) == 13);
    CHECK(prim_mask_sgpr(*copy) == 17);
    CHECK(prim_mask_sgpr(*rewritten) == -1);
    CHECK(prim_mask_sgpr(*computed) == -1);
    CHECK(prim_mask_sgpr(*late) == -1);
    CHECK(prim_mask_sgpr(*none) == -1);
}

TEST_CASE("rdna translate: pixel tables above the caller's user SGPR count are traced (PS 290a198e)") {
    // 17 user SGPRs: the sampler table is s[16:17] (high half 0) and the T# table s[12:13]. With
    // the caller's 13, s16 would start at 0 and the S# would not be traceable.
    const char* body = "s_mov_b32 s8, s17\ns_mov_b32 s17, 0\ns_mov_b32 s13, 0\n"
                       "s_load_dwordx8 s[24:31], s[12:13], 0x40\n"
                       "s_load_dwordx4 s[20:23], s[16:17], 0x520\n"
                       "s_mov_b32 m0, s8\nv_interp_p1_f32 v2, v0, attr0.x\nv_interp_p2_f32 v2, v1, attr0.x\n"
                       "s_waitcnt lgkmcnt(0)\n"
                       "image_sample v[4:7], v[2:3], s[24:31], s[20:23] dmask:0xf dim:SQ_RSRC_IMG_2D\n"
                       "s_waitcnt vmcnt(0)\nexp mrt0 v4, v5, v6, v7 done vm\ns_endpgm\n";
    auto ps = program(body, true);
    // Control: the same program without its M0 setup (no primitive mask to find).
    std::string no_m0 = body;
    no_m0.replace(no_m0.find("s_mov_b32 m0, s8\n"), 17, "");
    auto bare = program(no_m0.c_str(), true);
    if (!ps || !bare) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    ComputeOptions o; // as d3d12_xs for pixel stages
    o.stage = Stage::fragment;
    o.wave_size = 64;
    o.user_sgprs = 13;
    o.push_offset = 16;
    auto r = translate_stage(*ps, o);
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error()));
    REQUIRE(r->io.textures.size() == 1);
    CHECK(r->io.push_words == 16 + 17);
    CHECK(r->io.user_sgpr_reads == ((1u << 12) | (1u << 16))); // s17 only feeds M0
    // The S# root is a load through the user SGPR s16.
    const auto& nodes = r->io.nodes;
    const auto& s0 = nodes[static_cast<size_t>(r->io.textures[0].sampler[0])];
    REQUIRE(s0.op == shader::rdna::ExprNode::load);
    CHECK(nodes[static_cast<size_t>(s0.a)].op == shader::rdna::ExprNode::user);
    CHECK(nodes[static_cast<size_t>(s0.a)].imm == 16);
    CHECK(s0.imm == 0x520);
    auto refused = translate_stage(*bare, o);
    REQUIRE_FALSE(refused.has_value());
    CHECK_MESSAGE(refused.error().find("S# s[20:23] not traceable") != std::string::npos, refused.error());
}

TEST_CASE("rdna interp: DPP16 lane sources, FI, f32 modifiers and the refused forms") {
    // Hand-computed sources (not interp.cpp's dpp_source): v1 = 3 * lane + 1.
    const char* text = "v_mad_u32_u24 v1, v0, 3, 1\n"
                       "v_mov_b32_dpp v2, v1 quad_perm:[0,0,0,0] row_mask:0xf bank_mask:0xf fi:1\n"
                       "v_mov_b32_dpp v3, v1 quad_perm:[1,0,3,2] row_mask:0xf bank_mask:0xf fi:1\n"
                       "v_mov_b32_dpp v4, v1 quad_perm:[2,3,0,1] row_mask:0xf bank_mask:0xf fi:1\n"
                       "v_mov_b32_dpp v5, v1 quad_perm:[1,2,3,0] row_mask:0xf bank_mask:0xf fi:1\n"
                       "v_mov_b32_dpp v6, v1 row_mirror row_mask:0xf bank_mask:0xf fi:1\n"
                       "v_mov_b32_dpp v7, v1 row_half_mirror row_mask:0xf bank_mask:0xf fi:1\n"
                       "v_mov_b32 v9, v1\n"
                       "v_add_nc_u32_dpp v9, v9, v9 quad_perm:[3,2,1,0] row_mask:0xf bank_mask:0xf fi:1\n"
                       "s_endpgm\n";
    auto p32 = program(text), p64 = program(text, true);
    // FI: even lanes active read their odd neighbours (outside EXEC); odd lanes keep 5.
    auto fi = program("v_mad_u32_u24 v1, v0, 3, 1\nv_mov_b32 v3, 5\ns_mov_b32 exec_lo, 0x55555555\n"
                      "v_mov_b32_dpp v3, v1 quad_perm:[1,0,3,2] row_mask:0xf bank_mask:0xf fi:1\n"
                      "s_endpgm\n");
    // |src0| of the source lane and |src1| of the lane itself: v1 = -lane, v2 = lane - 40.
    auto mods = program("v_sub_nc_u32 v1, 0, v0\nv_cvt_f32_i32 v1, v1\nv_subrev_nc_u32 v2, 40, v0\n"
                        "v_cvt_f32_i32 v2, v2\n"
                        "v_max_f32_dpp v3, |v1|, |v2| quad_perm:[2,3,0,1] row_mask:0xf bank_mask:0xf fi:1\n"
                        "s_endpgm\n");
    auto shl = program("v_mov_b32_dpp v2, v0 row_shl:1 row_mask:0xf bank_mask:0xf fi:1\ns_endpgm\n");
    auto no_fi = program("v_mov_b32_dpp v2, v0 quad_perm:[1,0,3,2] row_mask:0xf bank_mask:0xf\ns_endpgm\n");
    auto bank = program("v_mov_b32_dpp v2, v0 quad_perm:[1,0,3,2] row_mask:0xf bank_mask:0x3 fi:1\ns_endpgm\n");
    auto dpp8 = program("v_mov_b32_dpp v2, v0 dpp8:[1,0,3,2,5,4,7,6] fi:1\ns_endpgm\n");
    auto cvt = program("v_cvt_f32_f16_dpp v2, |v0| quad_perm:[1,0,3,2] row_mask:0xf bank_mask:0xf fi:1\ns_endpgm\n");
    if (!p32 || !p64 || !fi || !mods || !shl || !no_fi || !bank || !dpp8 || !cvt) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Buffer buf{std::vector<uint8_t>(64, 0)};
    for (unsigned lanes : {32u, 64u}) {
        Wave w = fresh();
        w.lanes = lanes;
        w.s[op::kExecHi] = lanes == 64 ? 0xffffffffu : 0;
        for (unsigned l = 0; l < lanes; ++l)
            w.v[0][l] = l;
        auto r = run(lanes == 32 ? *p32 : *p64, w, buf.memory());
        REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
        auto v1 = [](unsigned l) { return 3 * l + 1; };
        for (unsigned l = 0; l < lanes; ++l) {
            CAPTURE(l);
            CHECK(w.v[2][l] == v1(l / 4 * 4));
            CHECK(w.v[3][l] == v1(l ^ 1));
            CHECK(w.v[4][l] == v1(l ^ 2));
            CHECK(w.v[5][l] == v1(l / 4 * 4 + (l + 1) % 4));
            CHECK(w.v[6][l] == v1(l / 16 * 16 + 15 - l % 16));
            CHECK(w.v[7][l] == v1(l / 8 * 8 + 7 - l % 8));
            CHECK(w.v[9][l] == v1(l ^ 3) + v1(l)); // the source read before the write
        }
    }
    {
        Wave w = fresh();
        auto r = run(*fi, w, buf.memory());
        REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
        for (unsigned l = 0; l < 32; ++l)
            CHECK(w.v[3][l] == (l % 2 == 0 ? 3 * (l + 1) + 1 : 5u));
    }
    {
        Wave w = fresh();
        auto r = run(*mods, w, buf.memory());
        REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
        for (unsigned l = 0; l < 32; ++l) {
            float out;
            std::memcpy(&out, &w.v[3][l], 4);
            const float a = std::fabs(-static_cast<float>(l ^ 2)), b = std::fabs(static_cast<float>(static_cast<int>(l) - 40));
            CHECK(out == std::fmax(a, b));
        }
    }
    auto refused = [&](const std::vector<Inst>& prog, const char* what) {
        Wave w = fresh();
        auto r = run(prog, w, buf.memory());
        REQUIRE_FALSE(r.has_value());
        CHECK_MESSAGE(r.error().message.find(what) != std::string::npos, r.error().message);
        ComputeOptions o;
        auto t = translate_compute(prog, o);
        REQUIRE_FALSE(t.has_value());
        CHECK_MESSAGE(t.error().find(what) != std::string::npos, t.error());
    };
    refused(*shl, "DPP control not supported");
    refused(*no_fi, "fetch inactive");
    refused(*bank, "row / bank mask");
    refused(*dpp8, "DPP8");
    refused(*cvt, "modifiers not supported on this instruction");
}
