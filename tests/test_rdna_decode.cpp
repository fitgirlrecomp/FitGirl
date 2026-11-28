// RDNA2 decoder (libs/shader/src/rdna) against llvm-mc (AMD's AMDGPU backend) as the oracle.
//  - synthetic: instructions assembled by llvm-mc -show-encoding decode to the same mnemonic and
//    length (and selected fields);
//  - corpus (HARNESS_RDNA_CORPUS_DIR: the title's code blobs, isa-code-*.bin, outside the
//    repository): every instruction llvm-mc decodes, found by its bytes, has the same mnemonic and
//    length in our decode. Skipped without llvm-mc or the corpus.
//    One documented exception: the title's programs start with v_nop_e64 carrying a literal
//    (a hash and a value in the literal dwords); llvm-mc rejects that encoding and decodes the
//    literal dwords as instructions. Those llvm-mc instructions inside one of our
//    v_nop-with-literal are counted (prefix_skipped), not compared.
#include <harness/process.hpp>

#include <doctest/doctest.h>

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "../libs/shader/src/rdna/decode.hpp"

namespace fs = std::filesystem;
using shader::rdna::Inst;

namespace {

struct McInst {
    std::string name;
    std::vector<uint8_t> bytes;
};

std::string normalize(std::string n) {
    for (const char* s : {"_e32", "_e64", "_dpp", "_sdwa"})
        if (n.size() > std::strlen(s) &&
            n.compare(n.size() - std::strlen(s), std::string::npos, s) == 0)
            n.resize(n.size() - std::strlen(s));
    return n;
}

// Runs llvm-mc on `input` (text written to a temporary file); empty when llvm-mc cannot be run.
// A run that fails (assembly error) fails the test.
std::optional<std::string> llvm_mc(const std::string& input, bool disassemble) {
    const fs::path tmp =
        fs::temp_directory_path() / ("rdna-oracle-" + std::to_string(::getpid()) + ".txt");
    {
        std::ofstream(tmp) << input;
    }
    std::vector<std::string> argv{"llvm-mc-19", "-arch=amdgcn", "-mcpu=gfx1030", "-show-encoding"};
    if (disassemble)
        argv.push_back("--disassemble");
    argv.push_back(tmp.string());
    auto r = harness::process::run_capture(argv, std::chrono::seconds(60), std::size_t{64} << 20);
    fs::remove(tmp);
    if (!r)
        return std::nullopt;
    REQUIRE_MESSAGE(r->exit_code == 0, "llvm-mc failed on its input (exit " << r->exit_code << ")");
    return r->out;
}

std::vector<McInst> parse(const std::string& out) {
    std::vector<McInst> v;
    static const std::regex line(R"(^\s+(\S+).*; encoding: \[([^\]]*)\])");
    std::istringstream in(out);
    for (std::string l; std::getline(in, l);) {
        std::smatch m;
        if (!std::regex_search(l, m, line))
            continue;
        McInst mi{normalize(m[1]), {}};
        std::stringstream bytes(m[2]);
        for (std::string b; std::getline(bytes, b, ',');)
            mi.bytes.push_back(static_cast<uint8_t>(std::stoul(b, nullptr, 16)));
        v.push_back(mi);
    }
    return v;
}

std::vector<uint32_t> to_words(const std::vector<uint8_t>& b) {
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
}

std::string hex_bytes(const std::vector<uint8_t>& b) {
    std::string s;
    char t[8];
    for (uint8_t c : b) {
        std::snprintf(t, sizeof t, "0x%02x ", c);
        s += t;
    }
    return s;
}

} // namespace

TEST_CASE("rdna decode: synthetic instructions assembled by llvm-mc") {
    const char* program = R"(s_mov_b32 s9, 0
s_load_dwordx4 s[16:19], s[8:9], 0x40
s_buffer_load_dword s8, s[16:19], 0xc
s_add_u32 s0, s1, 0x12345678
s_cmp_lg_u32 s2, 7
s_cbranch_scc1 3
s_and_saveexec_b32 s4, vcc_lo
s_waitcnt vmcnt(0) lgkmcnt(0)
v_lshl_add_u32 v2, s5, 3, v0
v_add_f32_e32 v1, v2, v3
v_add_f32_e64 v1, -v2, |v3| clamp
v_mov_b32_e32 v4, 1.0
v_cndmask_b32_e32 v5, v6, v7, vcc_lo
v_cmp_gt_u32_e32 vcc_lo, 64, v0
v_cmp_eq_u32_e64 s6, v1, v2
v_add_co_u32 v1, vcc_lo, v2, v3
v_fmaak_f32 v1, v2, v3, 0x3f800000
v_mov_b32_dpp v1, v2 quad_perm:[1,0,3,2] row_mask:0xf bank_mask:0xf
global_load_dword v1, v[2:3], off offset:16
global_store_dword v[2:3], v4, off
global_load_dwordx4 v[4:7], v0, s[8:9] offset:-32
buffer_load_dwordx3 v[1:3], v0, s[8:11], 0 idxen
ds_read_b32 v1, v2 offset:8
image_sample v[4:7], v[2:3], s[24:31], s[20:23] dmask:0xf dim:SQ_RSRC_IMG_2D
v_interp_p1_f32_e32 v2, v0, attr1.x
exp mrt0 v1, v2, v3, v4 done vm
v_pk_add_f16 v1, v2, v3
tbuffer_load_format_xyzw v[4:7], v0, s[8:11], 0 format:[BUF_FMT_8_8_8_8_UNORM] idxen offset:12
tbuffer_store_format_d16_xy v4, v0, s[8:11], 0 format:[BUF_FMT_32_FLOAT] idxen
s_endpgm
)";
    auto out = llvm_mc(program, false);
    if (!out) {
        MESSAGE("llvm-mc-19 not available: skipped");
        return;
    }
    const auto mc = parse(*out);
    REQUIRE(mc.size() == 30);
    for (const auto& m : mc) {
        const auto words = to_words(m.bytes);
        auto d = shader::rdna::decode(words);
        INFO(m.name << " bytes " << hex_bytes(m.bytes));
        REQUIRE(d.has_value());
        REQUIRE(d->size() == 1);
        const Inst& in = d->front();
        CHECK(in.dwords * 4u == m.bytes.size());
        REQUIRE(in.name != nullptr);
        CHECK(normalize(in.name) == m.name);
    }
    // Selected fields.
    auto one = [&](size_t i) {
        return shader::rdna::decode(to_words(mc[i].bytes))->front();
    };
    const Inst load = one(1);
    CHECK(load.sdata == 16);
    CHECK(load.sbase == 8);
    CHECK(load.mem_offset == 0x40);
    const Inst add = one(3);
    CHECK(add.has_literal);
    CHECK(add.literal == 0x12345678);
    const Inst lshl = one(8);
    CHECK(lshl.dst == 256 + 2);
    CHECK(lshl.src[0] == 5);
    CHECK(lshl.src[1] == 128 + 3);
    CHECK(lshl.src[2] == 256 + 0);
    const Inst vadd = one(10);
    CHECK(vadd.neg == 1);
    CHECK(vadd.abs == 2);
    CHECK(vadd.clamp);
    const Inst gl = one(20);
    CHECK(gl.mem_offset == -32);
    CHECK(gl.saddr == 8);
    CHECK(gl.vaddr == 0);
    CHECK(gl.dst == 256 + 4);
    const Inst br = one(5);
    CHECK(br.simm16 == 3);
}

TEST_CASE("rdna decode: title corpus agrees with llvm-mc") {
    const char* dir = std::getenv("HARNESS_RDNA_CORPUS_DIR");
    if (dir == nullptr || !fs::is_directory(dir)) {
        MESSAGE("HARNESS_RDNA_CORPUS_DIR not set: skipped");
        return;
    }
    size_t files = 0, compared = 0, ours = 0, prefix_skipped = 0;
    std::map<std::string, size_t> mismatches;
    for (const auto& e : fs::directory_iterator(dir)) {
        const std::string n = e.path().filename().string();
        if (n.rfind("isa-code-", 0) != 0 || e.path().extension() != ".bin")
            continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), {});
        if (bytes.size() % 4 != 0)
            continue;
        const auto words = to_words(bytes);
        auto d = shader::rdna::decode(words);
        if (!d) {
            ++mismatches["decode error: " + d.error().message];
            continue;
        }
        ++files;
        ours += d->size();
        std::map<uint32_t, const Inst*> by_offset;
        for (const Inst& in : *d)
            by_offset[in.offset] = &in;
        std::string text;
        for (uint8_t b : bytes) {
            char t[8];
            std::snprintf(t, sizeof t, "0x%02x ", b);
            text += t;
        }
        auto out = llvm_mc(text, true);
        if (!out) {
            MESSAGE("llvm-mc-19 not available: skipped");
            return;
        }
        size_t at = 0;
        for (const McInst& m : parse(*out)) {
            // locate this instruction's bytes from `at` (llvm-mc skips words it cannot decode)
            size_t pos = at;
            while (pos + m.bytes.size() <= bytes.size() &&
                   std::memcmp(bytes.data() + pos, m.bytes.data(), m.bytes.size()) != 0)
                pos += 4;
            if (pos + m.bytes.size() > bytes.size())
                break;
            at = pos + m.bytes.size();
            ++compared;
            const auto it = by_offset.find(static_cast<uint32_t>(pos));
            if (it == by_offset.end()) {
                auto inside = by_offset.upper_bound(static_cast<uint32_t>(pos));
                if (inside != by_offset.begin()) {
                    const Inst& host = *std::prev(inside)->second;
                    if (host.name != nullptr && std::strcmp(host.name, "v_nop") == 0 &&
                        host.has_literal && pos < host.offset + host.dwords * 4u) {
                        ++prefix_skipped;
                        --compared;
                        continue;
                    }
                }
                ++mismatches["not an instruction start for us: " + m.name];
                continue;
            }
            const Inst& in = *it->second;
            const std::string ours_name = in.name ? normalize(in.name) : "(unknown)";
            if (ours_name != m.name || in.dwords * 4u != m.bytes.size())
                ++mismatches[m.name + " vs " + ours_name +
                             (in.dwords * 4u != m.bytes.size() ? " (length)" : "")];
        }
    }
    MESSAGE("corpus: " << files << " programs, " << ours << " instructions decoded, " << compared
                       << " compared with llvm-mc, " << prefix_skipped
                       << " llvm-mc decodes inside v_nop literals skipped");
    for (const auto& [k, v] : mismatches)
        MESSAGE(v << "x " << k);
    CHECK(files > 0);
    CHECK(mismatches.empty());
}
