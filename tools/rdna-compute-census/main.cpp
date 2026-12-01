// rdna-compute-census: what the compute programs of a corpus need from the RDNA2 frontend, and the
// evidence for their wave size. Nothing is written; the output goes to stdout.
//
//   rdna-compute-census CORPUS_DIR MANIFEST_LOG [--top N] [--list KEY]
//
// CORPUS_DIR holds isa-code-<hash>.bin and isa-a-<hash>.bin; MANIFEST_LOG has the runtime's
// "isa-manifest cs" lines (code hash and register blob hash of each compute pipeline).
//
// Per program (distinct code hash):
//  - the register blob (rdna_compute_regs.hpp): workgroup size, w4 bit 20 ("z_flag"), RSRC2
//    LDS_SIZE (bits 15..23, granules of 128 dwords: AMD RDNA2 register reference), TG_SIZE_EN,
//    SCRATCH_EN;
//  - wave-size evidence in the code, independent of the blob: scalar instructions that operate on
//    EXEC or VCC as a 32-bit value (s_*_b32 with exec_lo / vcc_lo: wave32 code) or as a pair
//    (s_*_b64 with exec / vcc: wave64 code);
//  - LDS (ds_*) and s_barrier use;
//  - whole-program translation with the wave size the blob implies (z_flag set: 32), and each
//    distinct instruction alone (as tools/rdna-coverage), so every blocking instruction of a
//    program is counted, not only the first.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include "../../libs/shader/include/shader/rdna_compute_regs.hpp"
#include "../../libs/shader/src/rdna/decode.hpp"
#include "../../libs/shader/src/rdna/translate.hpp"

namespace fs = std::filesystem;
using namespace shader::rdna;

namespace {

std::vector<char> read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), {});
}

std::string normalize(std::string m) {
    m = std::regex_replace(m, std::regex(" at (byte|offset) [0-9]+"), "");
    m = std::regex_replace(m, std::regex(" \\(offset [0-9]+\\)"), "");
    m = std::regex_replace(m, std::regex("s\\[[0-9]+:[0-9]+\\]"), "s[..]");
    return m;
}

bool scalar_alu(Format f) {
    return f == Format::sop1 || f == Format::sop2 || f == Format::sopc || f == Format::sopk;
}

// Wave-size evidence of one instruction: +1 wave32 code, +2 wave64 code, 0 none.
int wave_evidence(const Inst& in) {
    if (in.name == nullptr || !scalar_alu(in.format))
        return 0;
    const std::string n = in.name;
    const bool b32 = n.ends_with("_b32") || n.ends_with("_i32") || n.ends_with("_u32");
    const bool b64 = n.ends_with("_b64") || n.ends_with("_u64");
    const uint16_t ops[3] = {in.dst, in.src[0], in.src[1]};
    const unsigned count = in.format == Format::sop1 ? 2 : 3;
    bool mask = false;
    for (unsigned i = 0; i < count; ++i)
        mask |= ops[i] == op::kExecLo || ops[i] == op::kVccLo;
    if (!mask)
        return 0;
    return b64 ? 2 : b32 ? 1 : 0;
}

struct Program {
    std::string hash;
    xsh_rdna_compute_regs regs{};
    unsigned threads = 0, lds_dwords = 0;
    unsigned w32_evidence = 0, w64_evidence = 0;
    bool lds = false, barrier = false;
    std::set<std::string> blocking; // distinct instructions the translator refuses alone
    std::string whole;              // whole-program translation: "" ok, else the error
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: rdna-compute-census CORPUS_DIR MANIFEST_LOG [--top N] [--list KEY]\n");
        return 2;
    }
    size_t top = 40;
    std::string list;
    for (int i = 3; i < argc; ++i) {
        if (std::string(argv[i]) == "--top" && i + 1 < argc)
            top = static_cast<size_t>(std::atoi(argv[++i]));
        else if (std::string(argv[i]) == "--list" && i + 1 < argc)
            list = argv[++i];
    }
    std::ifstream log(argv[2]);
    if (!log) {
        std::fprintf(stderr, "cannot read the manifest\n");
        return 2;
    }
    std::map<std::string, std::string> compute; // code hash -> register blob hash
    const std::regex code(" code=0x([0-9a-f]{16})"), blob_a(" a=0x([0-9a-f]{16})");
    std::string line;
    while (std::getline(log, line)) {
        std::smatch m;
        if (line.find("isa-manifest cs") == std::string::npos || !std::regex_search(line, m, code))
            continue;
        const std::string c = m[1];
        if (std::regex_search(line, m, blob_a))
            compute[c] = m[1];
    }

    std::map<std::string, int> alone[2]; // [wave64] instruction -> 1 supported, -1 refused
    std::vector<Program> programs;
    std::map<std::string, std::set<std::string>> dims; // "name dimN" -> programs
    std::map<std::string, std::pair<int, int>> evidence_names; // "hash name" -> (z_flag, b64)
    unsigned missing = 0, bad_blob = 0, bad_decode = 0;
    std::map<std::string, std::pair<uint64_t, std::set<std::string>>> histogram; // name -> count, programs
    for (const auto& [hash, a] : compute) {
        const std::vector<char> b = read_file(fs::path(argv[1]) / ("isa-code-" + hash + ".bin"));
        const std::vector<char> ab = read_file(fs::path(argv[1]) / ("isa-a-" + a + ".bin"));
        if (b.empty() || ab.empty()) {
            ++missing;
            continue;
        }
        Program p;
        p.hash = hash;
        if (!xsh_rdna_decode_compute_regs(ab.data(), ab.size(), &p.regs)) {
            ++bad_blob;
            continue;
        }
        p.threads = p.regs.threads[0] * p.regs.threads[1] * p.regs.threads[2];
        p.lds_dwords = ((p.regs.rsrc2 >> 15) & 0x1ffu) * 128u;
        std::vector<uint32_t> w(b.size() / 4);
        std::memcpy(w.data(), b.data(), w.size() * 4);
        auto d = decode(w);
        if (!d) {
            ++bad_decode;
            continue;
        }
        for (size_t i = 0; i < d->size(); ++i)
            if ((*d)[i].name && std::strcmp((*d)[i].name, "s_code_end") == 0) {
                d->resize(i);
                break;
            }
        const bool w64 = p.regs.z_flag == 0;
        for (const Inst& in : *d) {
            const int e = wave_evidence(in);
            p.w32_evidence += e == 1;
            p.w64_evidence += e == 2;
            if (e != 0) {
                std::string what = in.name;
                for (uint16_t o : {in.dst, in.src[0], in.src[1]})
                    if (o == op::kExecLo || o == op::kVccLo) {
                        what += o == op::kExecLo ? " exec" : " vcc";
                        break;
                    }
                evidence_names.emplace(hash + " " + what, std::make_pair(int(p.regs.z_flag), int(e == 2)));
            }
            std::string n = in.name ? in.name : "(unknown)";
            p.lds |= n.starts_with("ds_");
            p.barrier |= n == "s_barrier";
            if (in.dpp)
                n += "_dpp";
            if (in.sdwa)
                n += "_sdwa";
            if (in.format == Format::mimg)
                dims[n + " dim" + std::to_string(in.dim)].insert(hash);
            auto& h = histogram[n];
            ++h.first;
            h.second.insert(hash);
            int& s = alone[w64][n];
            if (s == 0) {
                const bool branch = in.format == Format::sopp && in.name &&
                                    (n == "s_branch" || n.starts_with("s_cbranch_"));
                if (branch) {
                    s = 1;
                } else {
                    Inst end{};
                    end.format = Format::sopp;
                    end.name = "s_endpgm";
                    end.offset = in.offset + in.dwords * 4;
                    std::vector<Inst> one{in, end};
                    // Alone, every SGPR is a user SGPR (descriptors are then traceable: what
                    // is tested is the instruction, not the program's descriptor provenance)
                    // and the workgroup has LDS.
                    ComputeOptions o;
                    o.wave_size = w64 ? 64 : 32;
                    o.local_size[0] = o.wave_size;
                    o.user_sgprs = 104;
                    o.lds_bytes = 65536;
                    auto r = translate_stage(one, o);
                    s = r ? 1 : -1;
                }
            }
            if (s < 0)
                p.blocking.insert(n);
        }
        ComputeOptions o; // as d3d12_xs would, with the blob's wave size
        o.wave_size = w64 ? 64 : 32;
        o.user_sgprs = p.regs.user_sgprs;
        for (int i = 0; i < 3; ++i) {
            o.tgid_sgpr[i] = p.regs.tgid_sgpr[i];
            o.local_size[i] = p.regs.threads[i];
        }
        o.tg_size_sgpr = p.regs.tg_size_sgpr;
        o.lds_bytes = p.lds_dwords * 4;
        o.local_id_vgprs = p.regs.local_id_vgprs;
        o.va_table_spec_id = 100;
        if (p.regs.scratch)
            p.whole = "scratch enabled";
        else if (auto r = translate_stage(*d, o); !r)
            p.whole = normalize(r.error());
        programs.push_back(std::move(p));
    }

    std::printf("compute programs in the manifest: %zu; censused %zu (missing files %u, other blob "
                "layout %u, decode failures %u)\n",
                compute.size(), programs.size(), missing, bad_blob, bad_decode);

    // 1. Wave size: blob bit vs code evidence.
    unsigned table[2][4] = {}; // [z_flag][none, w32 only, w64 only, both]
    for (const auto& p : programs) {
        const unsigned k = (p.w32_evidence ? 1u : 0u) | (p.w64_evidence ? 2u : 0u);
        ++table[p.regs.z_flag][k];
    }
    std::printf("\nwave-size evidence in the code (scalar ops on exec/vcc as b32 or b64) by w4 bit 20:\n");
    std::printf("  bit20  none  w32-only  w64-only  both\n");
    for (int z = 0; z < 2; ++z)
        std::printf("  %5d %5u %9u %9u %5u\n", z, table[z][0], table[z][1], table[z][2], table[z][3]);
    unsigned mult[2][3] = {}; // [z_flag][threads % 64 == 0, % 32 == 0 only, neither]
    for (const auto& p : programs)
        ++mult[p.regs.z_flag][p.threads % 64 == 0 ? 0 : p.threads % 32 == 0 ? 1 : 2];
    {
        std::map<std::string, unsigned> names[2][2]; // [z_flag][b64] instruction -> programs
        for (const auto& [n, z] : evidence_names)
            ++names[z.first][z.second][n.substr(17)];
        for (int z = 0; z < 2; ++z)
            for (int b = 0; b < 2; ++b) {
                std::vector<std::pair<unsigned, std::string>> o;
                for (const auto& [n, c] : names[z][b])
                    o.emplace_back(c, n);
                std::sort(o.rbegin(), o.rend());
                std::printf("  bit20=%d %s evidence:", z, b ? "b64" : "b32");
                for (size_t i = 0; i < o.size() && i < 8; ++i)
                    std::printf(" %s:%u", o[i].second.c_str(), o[i].first);
                std::printf("\n");
            }
    }
    std::printf("workgroup size by w4 bit 20:  multiple of 64 / of 32 only / neither\n");
    for (int z = 0; z < 2; ++z)
        std::printf("  bit20=%d  %u / %u / %u\n", z, mult[z][0], mult[z][1], mult[z][2]);

    // 2. LDS and barriers.
    unsigned lds_table[2][2] = {}; // [uses ds_][LDS_SIZE != 0]
    unsigned barrier = 0, tg_size = 0, scratch = 0;
    std::map<unsigned, unsigned> lds_sizes;
    for (const auto& p : programs) {
        ++lds_table[p.lds][p.lds_dwords != 0];
        barrier += p.barrier;
        tg_size += p.regs.tg_size_sgpr >= 0;
        scratch += p.regs.scratch != 0;
        if (p.lds_dwords)
            ++lds_sizes[p.lds_dwords * 4];
    }
    std::printf("\nLDS: uses ds_* and LDS_SIZE != 0: %u; ds_* with LDS_SIZE 0: %u; LDS_SIZE != 0 "
                "without ds_*: %u; neither: %u\n",
                lds_table[1][1], lds_table[1][0], lds_table[0][1], lds_table[0][0]);
    std::printf("LDS bytes (RSRC2.LDS_SIZE * 512):");
    for (const auto& [bytes, n] : lds_sizes)
        std::printf(" %u:%u", bytes, n);
    std::printf("\ns_barrier: %u programs; TG_SIZE_EN: %u; SCRATCH_EN: %u\n", barrier, tg_size, scratch);

    // 3. Translation.
    unsigned whole_ok = 0;
    std::map<std::string, unsigned> first;
    for (const auto& p : programs) {
        whole_ok += p.whole.empty();
        if (!p.whole.empty())
            ++first[p.whole];
    }
    std::printf("\nwhole-program translation (wave size from bit 20): %u of %zu\n", whole_ok,
                programs.size());
    std::vector<std::pair<unsigned, std::string>> order;
    for (const auto& [m, c] : first)
        order.emplace_back(c, m);
    std::sort(order.rbegin(), order.rend());
    for (size_t i = 0; i < order.size() && i < top; ++i)
        std::printf("  %5u  %s\n", order[i].first, order[i].second.c_str());

    // 4. Instructions refused alone: programs containing each, and programs whose only refused
    // instructions are within the top-k list (greedy by program count).
    std::map<std::string, unsigned> by_programs;
    for (const auto& p : programs)
        for (const auto& n : p.blocking)
            ++by_programs[n];
    std::vector<std::pair<unsigned, std::string>> ranked;
    for (const auto& [n, c] : by_programs)
        ranked.emplace_back(c, n);
    std::sort(ranked.rbegin(), ranked.rend());
    unsigned clean = 0;
    for (const auto& p : programs)
        clean += p.blocking.empty();
    std::printf("\ninstructions refused alone: %zu distinct; programs with none: %u\n", ranked.size(), clean);
    std::printf("  programs  occurrences  instruction  (cumulative programs with no refused instruction)\n");
    std::set<std::string> fixed;
    for (size_t i = 0; i < ranked.size() && i < top; ++i) {
        fixed.insert(ranked[i].second);
        unsigned free = 0;
        for (const auto& p : programs)
            free += std::all_of(p.blocking.begin(), p.blocking.end(),
                                [&](const std::string& n) { return fixed.count(n) != 0; });
        std::printf("  %8u  %11lu  %-28s (%u)\n", ranked[i].first,
                    static_cast<unsigned long>(histogram[ranked[i].second].first),
                    ranked[i].second.c_str(), free);
    }
    if (!list.empty() && list.ends_with("*")) { // instructions starting with the prefix
        const std::string prefix = list.substr(0, list.size() - 1);
        for (const auto& [n, h] : histogram)
            if (n.starts_with(prefix))
                std::printf("prefix %-28s programs %5zu occurrences %lu\n", n.c_str(), h.second.size(),
                            static_cast<unsigned long>(h.first));
        for (const auto& [n, h] : dims)
            if (n.starts_with(prefix))
                std::printf("mimg %-28s programs %5zu\n", n.c_str(), h.size());
        for (const auto& p : programs)
            if (p.lds && p.lds_dwords == 0)
                std::printf("ds_* without LDS_SIZE: %s\n", p.hash.c_str());
        return 0;
    }
    if (!list.empty())
        for (const auto& p : programs)
            if ((list.starts_with("err:") && p.whole.find(list.substr(4)) != std::string::npos) ||
                (list == "w32" && p.regs.z_flag) || (list == "lds" && p.lds) ||
                (list == "ok" && p.whole.empty()) || p.blocking.count(list))
                std::printf("list %s threads %u %u %u lds %u bit20 %u\n", p.hash.c_str(), p.regs.threads[0],
                            p.regs.threads[1], p.regs.threads[2], p.lds_dwords * 4, p.regs.z_flag);
    return 0;
}
