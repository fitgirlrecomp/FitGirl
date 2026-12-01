// Batch-1 instructions of the title compute census (tests/gpu/rdna_exec/alu_batch1*.s; row k of
// the results at data + 256 + 256 k: v4..v10 rows 1-7, v12..v19 8-15, v20, v21, v23..v28 16-23,
// v29, v31..v36, v38 24-31, v39 32, scalar rows 33-34) in the CPU
// reference interpreter, against expected values computed by hand from the AMD RDNA2 ISA guide's
// descriptions (a third source besides the interpreter and the translator, which the GPU test
// compares). The translations of both programs must pass spirv-val.
#include <doctest/doctest.h>

#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../libs/shader/src/rdna/interp.hpp"
#include "../libs/shader/src/rdna/translate.hpp"
#include "rdna_test_util.hpp"

using namespace shader::rdna;

namespace {

constexpr uint64_t kBase = 0x30000000;

std::string text_of(const char* file) {
    std::ifstream f(std::string(RDNA_PROGRAMS_DIR) + "/" + file);
    REQUIRE_MESSAGE(f.good(), "program not found: " << file);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

struct Run {
    std::vector<uint32_t> mem;
    uint32_t row(unsigned k, unsigned lane) const { return mem[(256 + 256 + 256 * k + 4 * lane) / 4]; }
};

// The harness's layout (rdna-exec --float-inputs): dwords 0-1 = data address (buffer + 256);
// data[lane] = a, data[32 + lane] = b, here chosen for the hand-computed values below.
std::optional<Run> run_program(const char* file, bool wave64, std::vector<uint32_t>* spirv) {
    auto words = rdna_test::assemble(text_of(file), wave64);
    if (!words)
        return std::nullopt;
    auto p = decode(*words);
    REQUIRE(p.has_value());
    Run r{std::vector<uint32_t>(16384 / 4, 0)};
    const uint64_t data = kBase + 256;
    r.mem[0] = static_cast<uint32_t>(data);
    r.mem[1] = static_cast<uint32_t>(data >> 32);
    for (uint32_t l = 0; l < 32; ++l) {
        r.mem[64 + l] = std::bit_cast<uint32_t>(static_cast<float>(l) * 0.75f - 7.0f);
        r.mem[96 + l] = 0x01000193u * (l + 1);
    }
    r.mem[64 + 4] = 5;
    r.mem[64 + 5] = 0x3f800000; // 1.0
    r.mem[64 + 6] = 0xbf800000; // -1.0
    r.mem[96 + 2] = 0xc0400000; // -3.0
    r.mem[96 + 3] = 0x7f800000; // +inf
    Memory m{[&](uint64_t a, void* out, uint32_t n) {
                 if (a < kBase || a + n > kBase + r.mem.size() * 4)
                     return false;
                 std::memcpy(out, reinterpret_cast<uint8_t*>(r.mem.data()) + (a - kBase), n);
                 return true;
             },
             [&](uint64_t a, const void* in, uint32_t n) {
                 if (a < kBase || a + n > kBase + r.mem.size() * 4)
                     return false;
                 std::memcpy(reinterpret_cast<uint8_t*>(r.mem.data()) + (a - kBase), in, n);
                 return true;
             },
             {},
             {}};
    Wave w;
    w.lanes = wave64 ? 64 : 32;
    w.s[0] = static_cast<uint32_t>(kBase);
    w.s[1] = static_cast<uint32_t>(kBase >> 32);
    w.set_mask(op::kExecLo, wave64 ? ~0ull : 0xffffffffull);
    for (unsigned l = 0; l < w.lanes; ++l)
        w.v[0][l] = l;
    auto res = run(*p, w, m);
    REQUIRE_MESSAGE(res.has_value(), (res ? "" : res.error().message));
    ComputeOptions o;
    o.wave_size = w.lanes;
    o.local_size[0] = w.lanes;
    o.user_sgprs = 2;
    auto spv = translate_compute(*p, o);
    REQUIRE_MESSAGE(spv.has_value(), (spv ? "" : spv.error()));
    *spirv = *spv;
    return r;
}

void check_valid(const std::vector<uint32_t>& spirv) {
    namespace fs = std::filesystem;
    const fs::path f = fs::temp_directory_path() / ("rdna-b1-" + std::to_string(::getpid()) + ".spv");
    std::ofstream(f, std::ios::binary)
        .write(reinterpret_cast<const char*>(spirv.data()), static_cast<std::streamsize>(spirv.size() * 4));
    const std::vector<std::string> argv{"spirv-val", "--target-env", "vulkan1.3", f.string()};
    auto r = harness::process::run_capture(argv, std::chrono::seconds(60));
    fs::remove(f);
    if (r)
        CHECK_MESSAGE(r->exit_code == 0, r->out);
}

// Scalar results (row 33, lanes 0..31), computed by hand: s12 = 5, s13 = 1.0f, s14 = -1.0f,
// s26 = -3.0f, s27 = +inf (bits).
constexpr uint32_t kScalarRow[32] = {
    0x8fcfe000, 0x100fe000, 0xbe400000, 1, 0xf8000001, 1, 0x3fffff, 1,  // mul_hi u/i, lshl2_add, lshl4_add, nor
    0xc07fffff, 0x3fffff, 0x3fbffffa, 0x807fffff, 0x280, 0xc0000000,    // nand, xnor, nor_b64, lshl_b64
    0x3fc00000, 0, 0x7f8000, 0, 0xfffff000, 0xfffff,                    // lshr_b64, ashr_i64, bfm_b64
    0, 0xc0400000, 0xc0403f80, 0x16, 0xc, 0xffffffff, 0xc00000, 4,      // pack ll/lh/hh, ff1 x3, absdiff x2
    1, 0, 0x80400008, 0xffff5cbf};                                       // bitcmp1/0, bitset, mulk+addk

} // namespace

TEST_CASE("rdna batch1: scalar and vector instructions against hand-computed values (wave32, wave64)") {
    for (const bool w64 : {false, true}) {
        CAPTURE(w64);
        std::vector<uint32_t> spirv;
        auto r = run_program(w64 ? "alu_batch1_w64.s" : "alu_batch1.s", w64, &spirv);
        if (!r) {
            MESSAGE("llvm-mc-19 not available: skipped");
            return;
        }
        check_valid(spirv);
        for (unsigned l = 0; l < 32; ++l) {
            CAPTURE(l);
            CHECK(r->row(33, l) == kScalarRow[l]);
        }
        // addk overflow, cmpk lg / gt_u32 / lt_i32 (s71 = 0xffff5cbf)
        CHECK(r->row(34, 0) == 0u);
        CHECK(r->row(34, 1) == 1u);
        CHECK(r->row(34, 2) == 1u);
        CHECK(r->row(34, 3) == 1u);
        // andn2_wrexec with EXEC 0x0000ffff (wave64: high half 0xf0): EXEC = S0 & ~EXEC = D
        CHECK(r->row(34, 4) == 0xffff0000u);
        CHECK(r->row(34, 5) == 1u);
        CHECK(r->row(34, 6) == 0xffff0000u);
        if (w64) {
            CHECK(r->row(34, 7) == 0x0ff00f00u);
            CHECK(r->row(34, 40) == 0x0ff00f00u);
        }
        const unsigned lanes = w64 ? 64 : 32;
        for (unsigned l = 0; l < lanes; ++l) {
            CAPTURE(l);
            const uint32_t below = l >= 32 ? 0xa5a5f0f1u : (0xa5a5f0f1u & ((1u << l) - 1));
            // mbcnt_lo(s4) then mbcnt_hi(-1): bits of 0xa5a5f0f1 below the lane, plus the
            // lanes 32.. below it in the upper half (wave64)
            CHECK(r->row(24, l) == static_cast<uint32_t>(std::popcount(below)) + (l >= 32 ? l - 32 : 0));
        }
        // ffbh on lane - 16 (lanes 0..31): u32 leading zeros, i32 bits equal to the sign after it
        CHECK(r->row(19, 0) == 0u);           // ffbh_u32(0xfffffff0)
        CHECK(r->row(19, 16) == 0xffffffffu); // ffbh_u32(0)
        CHECK(r->row(19, 17) == 31u);         // ffbh_u32(1)
        CHECK(r->row(20, 0) == 27u);          // ffbh_i32(-16)
        CHECK(r->row(20, 15) == 0xffffffffu); // ffbh_i32(-1)
        CHECK(r->row(20, 16) == 0xffffffffu); // ffbh_i32(0)
        CHECK(r->row(20, 17) == 30u);         // ffbh_i32(1)
        // writelane: v34 = lane, lane 5 = s13 (1.0f), lane 31 = s26; wave64: lane 45 = s14
        CHECK(r->row(28, 4) == 4u);
        CHECK(r->row(28, 5) == 0x3f800000u);
        CHECK(r->row(28, 31) == 0xc0400000u);
        if (w64)
            CHECK(r->row(28, 45) == 0xbf800000u);
        // swap: rows 29 / 30 = b / a
        CHECK(r->row(29, 3) == 0x7f800000u);
        CHECK(r->row(30, 5) == 0x3f800000u);
        // cmpx_class(a, 0x3c = -inf, -normal, -denormal, -0): v33 = 9 where a is negative, else 7. a = 0.75 l - 7 except lanes 4 (5: +denormal bits), 5 (1.0), 6 (-1.0).
        CHECK(r->row(27, 0) == 9u);  // -7.0
        CHECK(r->row(27, 4) == 7u);  // bits 5: positive denormal
        CHECK(r->row(27, 5) == 7u);  // +1.0
        CHECK(r->row(27, 6) == 9u);  // -1.0
        CHECK(r->row(27, 10) == 7u); // +0.5
        // lshlrev_b64 (lanes 0..31: shift = lane): row 31 low dword, row 32 high dword
        const uint64_t a8 = (uint64_t{0x01000193u * 9} << 32) | std::bit_cast<uint32_t>(8 * 0.75f - 7.0f);
        CHECK(r->row(31, 8) == static_cast<uint32_t>(a8 << 8));
        CHECK(r->row(32, 8) == static_cast<uint32_t>((a8 << 8) >> 32));
        // cvt_f32_f16(-|b|) of lane 2: b = 0xc0400000, low half 0 -> -0.0
        CHECK(r->row(22, 2) == 0x80000000u);
        // mul_legacy: lane 4 a = 5 (denormal bits, not zero) * b; lane with a == 0: none here, so
        // b == +inf (lane 3) with a = -4.75: -inf
        CHECK(r->row(23, 3) == 0xff800000u);
    }
}

TEST_CASE("rdna batch1: buffer_load/store_format with the V#'s format (hand-computed values)") {
    auto words = rdna_test::assemble(text_of("buffer_format.s"));
    if (!words)
        return;
    auto p = decode(*words);
    REQUIRE(p.has_value());
    std::vector<uint32_t> mem(16384 / 4, 0xcdcdcdcdu);
    for (uint32_t i = 0; i < 0x400 / 4 * 3; ++i) // input elements: 16 bytes per record
        mem[0x400 / 4 + i] = 0x9e3779b9u * (i + 1);
    Memory m{[&](uint64_t a, void* out, uint32_t n) {
                 if (a < kBase || a + n > kBase + mem.size() * 4)
                     return false;
                 std::memcpy(out, reinterpret_cast<uint8_t*>(mem.data()) + (a - kBase), n);
                 return true;
             },
             [&](uint64_t a, const void* in, uint32_t n) {
                 if (a < kBase || a + n > kBase + mem.size() * 4)
                     return false;
                 std::memcpy(reinterpret_cast<uint8_t*>(mem.data()) + (a - kBase), in, n);
                 return true;
             },
             {},
             {}};
    const std::vector<uint32_t> input = mem;
    Wave w;
    w.s[0] = static_cast<uint32_t>(kBase);
    w.s[1] = static_cast<uint32_t>(kBase >> 32);
    w.s[op::kExecLo] = 0xffffffffu;
    for (unsigned l = 0; l < 32; ++l)
        w.v[0][l] = l;
    auto r = run(*p, w, m);
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    auto out = [&](unsigned k, unsigned lane, unsigned c) { return mem[(0x1000 + 512 * k + 16 * lane) / 4 + c]; };
    auto in_byte = [&](unsigned lane, unsigned b) {
        return (input[(0x400 + 16 * lane) / 4 + b / 4] >> (8 * (b % 4))) & 0xffu;
    };
    for (unsigned l : {0u, 7u, 23u}) {
        CAPTURE(l);
        for (unsigned c = 0; c < 4; ++c) // 8_8_8_8_UNORM: byte * f32(1 / 255)
            CHECK(out(0, l, c) == std::bit_cast<uint32_t>(static_cast<float>(in_byte(l, c)) * (1.0f / 255.0f)));
        const int32_t s8 = static_cast<int8_t>(in_byte(l, 0)); // 8_SINT: sign-extended, then 0, 0, 1
        CHECK(out(4, l, 0) == static_cast<uint32_t>(s8));
        CHECK(out(4, l, 1) == 0u);
        CHECK(out(4, l, 3) == 1u);
        for (unsigned c = 0; c < 4; ++c) {
            CHECK(out(6, l, c) == 0u);           // INVALID format
            CHECK(out(7, l, c) == out(0, l, 3 - c)); // dst_sel W Z Y X
        }
        CHECK(out(3, l, 2) == 0u);    // 32_32_UINT read as xyz: Z, a channel the format lacks, is 0
        CHECK(out(3, l, 3) == 0x77u); // (not loaded: v15)
    }
    for (unsigned l = 24; l < 32; ++l) // index >= 24 records: zeros
        CHECK(out(0, l, 0) == 0u);
    // store 8_8_8_8_UNORM of the loaded UNORM values: the original bytes back (x * 255 + 0.5)
    for (unsigned l : {0u, 7u, 23u})
        CHECK(mem[(0x2800 + 16 * l) / 4] == input[(0x400 + 16 * l) / 4]);
}
