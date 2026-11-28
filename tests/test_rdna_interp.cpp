// RDNA2 CPU reference interpreter (libs/shader/src/rdna/interp.*) on programs assembled by
// llvm-mc, against closed-form expectations. These programs are also the GPU execution tests'
// programs (tests/gpu/rdna_exec), so interpreter and translated SPIR-V are compared on them.
#include <doctest/doctest.h>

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
    auto p = program("v_sin_f32 v1, v0\ns_endpgm\n");
    if (!p) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    Buffer buf{std::vector<uint8_t>(16, 0)};
    Wave w = fresh();
    auto r = run(*p, w, buf.memory());
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().message.find("v_sin_f32") != std::string::npos);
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
    auto p = program("v_sin_f32 v1, v0\ns_endpgm\n");
    if (!p)
        return;
    auto spv = translate_compute(*p, ComputeOptions{});
    REQUIRE_FALSE(spv.has_value());
    CHECK(spv.error().find("v_sin_f32") != std::string::npos);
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
