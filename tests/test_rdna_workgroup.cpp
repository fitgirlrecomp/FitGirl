// RDNA2 compute workgroups in the CPU reference interpreter (run_workgroup: waves sharing LDS,
// s_barrier) and their translation (LDS as Workgroup memory, partial waves, the thread-group
// word): closed-form expectations written from the programs, independent of both. The GPU side
// of the same programs is tests/gpu/rdna_exec (lds_w32.s, lds_w64.s, ds_ops.s).
#include <doctest/doctest.h>

#include <algorithm>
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

constexpr uint64_t kBase = 0x20000000;

struct Mem {
    std::vector<uint8_t> bytes, lds;
    Memory memory() {
        Memory m{[this](uint64_t a, void* out, uint32_t n) {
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
        m.lds = lds.data();
        m.lds_bytes = static_cast<uint32_t>(lds.size());
        return m;
    }
    uint32_t dword(size_t i) const {
        uint32_t v;
        std::memcpy(&v, bytes.data() + i * 4, 4);
        return v;
    }
};

std::string file_text(const char* file) {
    std::ifstream f(std::string(RDNA_PROGRAMS_DIR) + "/" + file);
    REQUIRE_MESSAGE(f.good(), "program not found: " << file);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

std::optional<std::vector<Inst>> program(const std::string& text, bool wave64 = false) {
    auto words = rdna_test::assemble(text, wave64);
    if (!words)
        return std::nullopt;
    auto d = decode(*words);
    REQUIRE(d.has_value());
    return *d;
}

// The waves of one workgroup of `threads` threads (local size x, y, z), as the hardware starts
// them: s[0:1] buffer, s2..s4 workgroup id, s5 thread-group word, v0..v2 local id, EXEC = the
// lanes of existing threads.
std::vector<Wave> waves_of(unsigned lanes, const uint32_t local[3], uint32_t group) {
    const uint32_t threads = local[0] * local[1] * local[2];
    const uint32_t n = (threads + lanes - 1) / lanes;
    std::vector<Wave> ws(n);
    for (uint32_t w = 0; w < n; ++w) {
        Wave& v = ws[w];
        v.lanes = lanes;
        v.s[0] = static_cast<uint32_t>(kBase);
        v.s[1] = static_cast<uint32_t>(kBase >> 32);
        v.s[2] = group;
        v.s[5] = (w << 6) | n;
        uint64_t exec = 0;
        for (unsigned l = 0; l < lanes; ++l) {
            const uint32_t t = w * lanes + l;
            exec |= t < threads ? uint64_t{1} << l : 0;
            v.v[0][l] = t % local[0];
            v.v[1][l] = (t / local[0]) % local[1];
            v.v[2][l] = t / (local[0] * local[1]);
        }
        v.set_mask(op::kExecLo, exec);
    }
    return ws;
}

bool spirv_valid(const std::vector<uint32_t>& words, std::string* out) {
    namespace fs = std::filesystem;
    const fs::path f = fs::temp_directory_path() / ("rdna-wg-" + std::to_string(::getpid()) + ".spv");
    {
        std::ofstream o(f, std::ios::binary);
        o.write(reinterpret_cast<const char*>(words.data()), static_cast<std::streamsize>(words.size() * 4));
    }
    const std::vector<std::string> argv{"spirv-val", "--target-env", "vulkan1.3", f.string()};
    auto r = harness::process::run_capture(argv, std::chrono::seconds(60));
    fs::remove(f);
    if (!r)
        return true; // no spirv-val: not checked here (the GPU tests run the code)
    *out = r->out;
    return r->exit_code == 0;
}

} // namespace

TEST_CASE("rdna workgroup: LDS, barriers, partial waves and the thread-group word (wave32, wave64)") {
    for (const bool w64 : {false, true}) {
        CAPTURE(w64);
        auto p = program(file_text(w64 ? "lds_w64.s" : "lds_w32.s"), w64);
        if (!p) {
            MESSAGE("llvm-mc-19 not available: skipped");
            return;
        }
        const unsigned lanes = w64 ? 64 : 32;
        const uint32_t local[3] = {8, 5, 2};
        Mem m{std::vector<uint8_t>(2 * 80 * 32, 0xcd), {}};
        for (uint32_t g = 0; g < 2; ++g) {
            m.lds.assign(1024, 0);
            auto ws = waves_of(lanes, local, g);
            auto r = run_workgroup(*p, ws, m.memory());
            REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
        }
        uint32_t mx = 0;
        for (uint32_t t = 0; t < 80; ++t)
            mx = std::max(mx, t ^ 0x35u);
        const uint32_t waves = (80 + lanes - 1) / lanes;
        for (uint32_t g = 0; g < 2; ++g)
            for (uint32_t t = 0; t < 80; ++t) {
                const uint32_t j = (t + 37) % 80;
                const uint32_t expect[8] = {3 * j + 1, 3160, mx, (j ^ 0x5au) & 0xff, (j * 257) & 0xffff,
                                            (t / 8) % 5, ((t / lanes) << 6) | waves, t};
                for (uint32_t k = 0; k < 8; ++k)
                    CHECK(m.dword((g * 80 + t) * 8 + k) == expect[k]);
            }
        // (A store by a missing lane of the last wave would land past the buffer and stop the run.)

        ComputeOptions o;
        o.wave_size = lanes;
        o.user_sgprs = 2;
        o.tgid_sgpr[0] = 2, o.tgid_sgpr[1] = 3, o.tgid_sgpr[2] = 4;
        o.tg_size_sgpr = 5;
        o.local_size[0] = 8, o.local_size[1] = 5, o.local_size[2] = 2;
        o.local_id_vgprs = 3;
        o.lds_bytes = 1024;
        auto spv = translate_compute(*p, o);
        REQUIRE_MESSAGE(spv.has_value(), (spv ? "" : spv.error()));
        std::string log;
        CHECK_MESSAGE(spirv_valid(*spv, &log), log);
        o.lds_bytes = 0; // LDS instructions need LDS
        auto none = translate_compute(*p, o);
        REQUIRE_FALSE(none.has_value());
        CHECK(none.error().find("lds_bytes") != std::string::npos);
    }
}

TEST_CASE("rdna workgroup: a barrier orders LDS between waves (a wave reads what a later wave wrote)") {
    // Wave w writes its index at LDS[w]; after the barrier every lane reads LDS[(w + 1) % 2].
    // Without the barrier the interpreter's wave order would make wave 0 read 0.
    const char* text = R"(
  s_lshr_b32 s6, s5, 6
  v_mov_b32 v1, s6
  v_add_nc_u32 v1, 0x100, v1
  v_mov_b32 v2, 0
  s_lshl_b32 s7, s6, 2
  v_mov_b32 v3, s7
  ds_write_b32 v3, v1
  s_waitcnt lgkmcnt(0)
  s_barrier
  s_xor_b32 s8, s6, 1
  s_lshl_b32 s8, s8, 2
  v_mov_b32 v4, s8
  ds_read_b32 v5, v4
  s_waitcnt lgkmcnt(0)
  v_lshlrev_b32 v6, 2, v0
  global_store_dword v6, v5, s[0:1]
  s_endpgm
)";
    auto p = program(text);
    if (!p)
        return;
    const uint32_t local[3] = {64, 1, 1};
    Mem m{std::vector<uint8_t>(256, 0), std::vector<uint8_t>(64, 0)};
    auto ws = waves_of(32, local, 0);
    auto r = run_workgroup(*p, ws, m.memory());
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    for (uint32_t t = 0; t < 64; ++t)
        CHECK(m.dword(t) == 0x100u + ((t / 32) ^ 1));
    // A lone wave (run): s_barrier is a no-op.
    Wave w = ws[0];
    w.pc = 0, w.done = false;
    CHECK(run(*p, w, m.memory()).has_value());
}

TEST_CASE("rdna workgroup: ds_* semantics (closed form): range, d16, two-address, atomics with return") {
    // 8 lanes (one partial wave), LDS 0x210 bytes. Per lane l, out[l * 8 + k]: an out-of-range
    // read, d16 / d16_hi reads, ds_add_rtn (lane order), ds_cmpst_rtn, write2st64 / read2st64,
    // an out-of-range signed byte read.
    const char* text = R"(
  v_lshlrev_b32 v1, 2, v0
  v_add_nc_u32 v2, 0x1000, v0
  ds_write_b32 v1, v2
  v_mov_b32 v3, 0x400
  ds_write_b32 v3, v2
  ds_read_b32 v4, v3
  v_mov_b32 v5, 0xffff0000
  ds_read_u16_d16 v5, v1
  v_mov_b32 v6, 0x0000ffff
  ds_read_u16_d16_hi v6, v1
  v_mov_b32 v7, 0x80
  v_mov_b32 v8, 0
  s_mov_b32 exec_lo, 1
  ds_write_b32 v7, v8
  s_mov_b32 exec_lo, 0xff
  v_add_nc_u32 v9, 1, v0
  ds_add_rtn_u32 v10, v7, v9
  v_mov_b32 v11, 0x84
  s_mov_b32 exec_lo, 1
  ds_write_b32 v11, v8
  s_mov_b32 exec_lo, 0xff
  v_mov_b32 v12, 3
  ds_cmpst_rtn_b32 v13, v11, v8, v12
  v_lshlrev_b32 v14, 3, v0
  v_add_nc_u32 v15, 0x2000, v0
  v_add_nc_u32 v16, 0x3000, v0
  ds_write2st64_b32 v14, v15, v16 offset0:0 offset1:1
  ds_read2st64_b32 v[17:18], v14 offset0:0 offset1:1
  v_mov_b32 v19, 0x7777
  ds_read_i8 v20, v19
  v_lshlrev_b32 v21, 5, v0
  global_store_dword v21, v4, s[0:1]
  global_store_dword v21, v5, s[0:1] offset:4
  global_store_dword v21, v6, s[0:1] offset:8
  global_store_dword v21, v10, s[0:1] offset:12
  global_store_dword v21, v13, s[0:1] offset:16
  global_store_dword v21, v17, s[0:1] offset:20
  global_store_dword v21, v18, s[0:1] offset:24
  global_store_dword v21, v20, s[0:1] offset:28
  s_endpgm
)";
    auto p = program(text);
    if (!p)
        return;
    const uint32_t local[3] = {8, 1, 1};
    Mem m{std::vector<uint8_t>(8 * 32, 0xee), std::vector<uint8_t>(0x210, 0)};
    // ds_write2st64_b32: addresses 8 l and 8 l + 256 (offset1 1 = 64 elements of 4 bytes)
    auto ws = waves_of(32, local, 0);
    auto r = run_workgroup(*p, ws, m.memory());
    REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().message));
    uint32_t sum = 0;
    for (uint32_t l = 0; l < 8; ++l) {
        CAPTURE(l);
        CHECK(m.dword(l * 8 + 0) == 0u);                     // 0x400 is out of range: 0
        CHECK(m.dword(l * 8 + 1) == (0xffff0000u | (0x1000u + l))); // d16: high half kept
        CHECK(m.dword(l * 8 + 2) == (((0x1000u + l) << 16) | 0xffffu));
        CHECK(m.dword(l * 8 + 3) == sum); // lanes in ascending order (interpreter's order)
        sum += l + 1;
        CHECK(m.dword(l * 8 + 4) == (l == 0 ? 0u : 3u)); // cmpst: 0 == 0 -> 3 for lane 0
        CHECK(m.dword(l * 8 + 5) == 0x2000u + l);
        CHECK(m.dword(l * 8 + 6) == 0x3000u + l);
        CHECK(m.dword(l * 8 + 7) == 0u); // 0x7777 out of range
    }
    // Misaligned accesses are not modelled: refused.
    auto q = program("v_mov_b32 v1, 2\nds_read_b32 v2, v1\ns_endpgm\n");
    REQUIRE(q.has_value());
    auto ws2 = waves_of(32, local, 0);
    auto r2 = run_workgroup(*q, ws2, m.memory());
    REQUIRE_FALSE(r2.has_value());
    CHECK(r2.error().message.find("misaligned") != std::string::npos);
}
