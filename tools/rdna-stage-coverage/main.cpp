// rdna-stage-coverage: how many whole vertex / pixel programs of a corpus the RDNA2 frontend
// translates, with the options d3d12_xs uses, and (--validate) how many of those spirv-val accepts.
// Neither number says anything about execution: only the GPU tests verify that.
//
//   rdna-stage-coverage CORPUS_DIR MANIFEST_LOG [--validate] [--top N] [--list] [--user-sgprs N]
//
// CORPUS_DIR holds isa-code-<hash>.bin; MANIFEST_LOG has the runtime's "isa-manifest gfx" lines,
// which pair the code hashes of each pipeline (pixel stage first, then vertex). Output: aggregate
// counts and failure messages with offsets removed. Nothing is written.
//
// Compute programs ("isa-manifest cs" lines, which also name the register blob isa-a-<hash>.bin)
// are translated with the options d3d12_xs derives from that blob (user SGPRs, workgroup id
// SGPRs, local id VGPRs, workgroup size; wave64). --program HASH prints one compute program's
// interface (user SGPRs read, push words, textures) or its failure.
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
#include <unistd.h>
#include <vector>

#include "../../libs/shader/include/shader/rdna_compute_regs.hpp"
#include "../../libs/shader/src/rdna/decode.hpp"
#include "../../libs/shader/src/rdna/translate.hpp"

namespace fs = std::filesystem;
using namespace shader::rdna;

namespace {

bool spirv_valid(const std::vector<uint32_t>& words) {
    const std::string path = (fs::temp_directory_path() / ("rdna-stage-" + std::to_string(getpid()) + ".spv")).string();
    {
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(words.data()), static_cast<std::streamsize>(words.size() * 4));
    }
    const std::string cmd = "spirv-val --target-env vulkan1.3 '" + path + "' >/dev/null 2>&1";
    const bool ok = std::system(cmd.c_str()) == 0;
    fs::remove(path);
    return ok;
}

std::string normalize(std::string m) {
    m = std::regex_replace(m, std::regex(" at (byte|offset) [0-9]+"), "");
    m = std::regex_replace(m, std::regex(" \\(offset [0-9]+\\)"), "");
    m = std::regex_replace(m, std::regex("s\\[[0-9]+:[0-9]+\\]"), "s[..]");
    return m;
}

struct Totals {
    unsigned programs = 0, translated = 0, valid = 0;
    std::map<std::string, unsigned> failures;
    std::map<size_t, unsigned> textures; // translated pixel programs by texture pair count
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: rdna-stage-coverage CORPUS_DIR MANIFEST_LOG [--validate] [--top N] [--list] [--user-sgprs N]\n");
        return 2;
    }
    bool validate = false;
    size_t top = 12;
    std::string only;
    uint32_t gfx_user_sgprs = 13; // as d3d12_xs today (--user-sgprs N: what-if)
    bool list = false;            // --list: one line per graphics program (hash, stage, result)
    for (int i = 3; i < argc; ++i) {
        if (std::string(argv[i]) == "--validate")
            validate = true;
        else if (std::string(argv[i]) == "--top" && i + 1 < argc)
            top = static_cast<size_t>(std::atoi(argv[++i]));
        else if (std::string(argv[i]) == "--list")
            list = true;
        else if (std::string(argv[i]) == "--user-sgprs" && i + 1 < argc)
            gfx_user_sgprs = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (std::string(argv[i]) == "--program" && i + 1 < argc)
            only = argv[++i];
    }
    std::ifstream log(argv[2]);
    if (!log) {
        std::fprintf(stderr, "cannot read the manifest\n");
        return 2;
    }
    std::set<std::string> pixel, vertex;
    std::map<std::string, std::string> compute; // code hash -> register blob hash
    const std::regex code(" code=0x([0-9a-f]{16})"), blob_a(" a=0x([0-9a-f]{16})");
    const std::regex probe("(pixel|vertex) code_hash=0x([0-9a-f]{1,16})");
    std::string line;
    while (std::getline(log, line)) {
        std::smatch m;
        if (line.find("isa-manifest cs") != std::string::npos && std::regex_search(line, m, code)) {
            const std::string c = m[1];
            if (std::regex_search(line, m, blob_a))
                compute[c] = m[1];
            continue;
        }
        if (line.find("isa-manifest gfx") == std::string::npos) {
            if (std::regex_search(line, m, probe)) {
                const std::string h =
                    std::string(16 - static_cast<size_t>(m[2].length()), '0') + m[2].str();
                (m[1] == "pixel" ? pixel : vertex).insert(h);
            }
            continue;
        }
        std::vector<std::string> codes;
        for (std::sregex_iterator it(line.begin(), line.end(), code), end; it != end; ++it)
            codes.push_back((*it)[1]);
        if (codes.size() >= 2) {
            pixel.insert(codes[0]);
            vertex.insert(codes[1]);
        }
    }
    Totals totals[2];
    for (int stage = 0; stage < 2; ++stage) {
        for (const auto& hash : stage == 0 ? pixel : vertex) {
            std::ifstream f(fs::path(argv[1]) / ("isa-code-" + hash + ".bin"), std::ios::binary);
            if (!f)
                continue;
            std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
            std::vector<uint32_t> w(b.size() / 4);
            std::memcpy(w.data(), b.data(), w.size() * 4);
            Totals& t = totals[stage];
            ++t.programs;
            auto program = decode(w);
            if (!program) {
                ++t.failures["decode: " + normalize(program.error().message)];
                continue;
            }
            for (size_t i = 0; i < program->size(); ++i)
                if ((*program)[i].name && std::strcmp((*program)[i].name, "s_code_end") == 0) {
                    program->resize(i);
                    break;
                }
            ComputeOptions o; // as d3d12_xs rdna_translate_stage
            o.stage = stage == 0 ? Stage::fragment : Stage::vertex;
            o.wave_size = 64;
            o.bary_i = 0;
            o.bary_j = 1;
            o.user_sgprs = gfx_user_sgprs;
            o.push_offset = stage == 0 ? 16 : 0;
            o.va_table_spec_id = 100;
            auto r = translate_stage(*program, o);
            if (list)
                std::printf("list %s %s %s\n", hash.c_str(), stage == 0 ? "pixel" : "vertex",
                            r ? "translated" : normalize(r.error()).c_str());
            if (!r) {
                ++t.failures[normalize(r.error())];
                continue;
            }
            ++t.translated;
            if (stage == 0)
                ++t.textures[r->io.textures.size()];
            if (validate && spirv_valid(r->spirv))
                ++t.valid;
        }
    }
    // Compute.
    Totals ct;
    for (const auto& [hash, a] : compute) {
        if (!only.empty() && hash != only)
            continue;
        auto read = [&](const std::string& name) {
            std::ifstream f(fs::path(argv[1]) / name, std::ios::binary);
            return std::vector<char>((std::istreambuf_iterator<char>(f)), {});
        };
        const std::vector<char> b = read("isa-code-" + hash + ".bin"), ab = read("isa-a-" + a + ".bin");
        if (b.empty())
            continue;
        ++ct.programs;
        xsh_rdna_compute_regs regs{};
        if (!xsh_rdna_decode_compute_regs(ab.data(), ab.size(), &regs)) {
            ++ct.failures["register blob not of the observed layout"];
            continue;
        }
        std::vector<uint32_t> w(b.size() / 4);
        std::memcpy(w.data(), b.data(), w.size() * 4);
        auto program = decode(w);
        if (!program) {
            ++ct.failures["decode: " + normalize(program.error().message)];
            continue;
        }
        for (size_t i = 0; i < program->size(); ++i)
            if ((*program)[i].name && std::strcmp((*program)[i].name, "s_code_end") == 0) {
                program->resize(i);
                break;
            }
        ComputeOptions o; // as d3d12_xs isa compute pipelines
        o.stage = Stage::compute;
        o.wave_size = 64;
        o.user_sgprs = regs.user_sgprs;
        for (int i = 0; i < 3; ++i) {
            o.tgid_sgpr[i] = regs.tgid_sgpr[i];
            o.local_size[i] = regs.threads[i];
        }
        o.local_id_vgprs = regs.local_id_vgprs;
        o.va_table_spec_id = 100;
        const uint32_t threads = regs.threads[0] * regs.threads[1] * regs.threads[2];
        if (threads % 64 != 0 || regs.tg_size_sgpr >= 0 || regs.scratch) {
            ++ct.failures[threads % 64 != 0 ? "workgroup not a multiple of 64 threads"
                          : regs.scratch     ? "scratch enabled"
                                             : "thread-group size SGPR enabled"];
            continue;
        }
        auto r = translate_stage(*program, o);
        if (!r) {
            ++ct.failures[normalize(r.error())];
            if (!only.empty())
                std::printf("cs %s: %s\n", hash.c_str(), r.error().c_str());
            continue;
        }
        ++ct.translated;
        ++ct.textures[r->io.textures.size()];
        if (validate && spirv_valid(r->spirv))
            ++ct.valid;
        if (!only.empty())
            std::printf("cs %s: threads %u %u %u user_sgprs %u tgid %d %d %d local_vgprs %u "
                        "user_sgpr_reads 0x%x push_words %u textures %zu words %zu\n",
                        hash.c_str(), regs.threads[0], regs.threads[1], regs.threads[2],
                        regs.user_sgprs, regs.tgid_sgpr[0], regs.tgid_sgpr[1], regs.tgid_sgpr[2],
                        regs.local_id_vgprs, r->io.user_sgpr_reads, r->io.push_words,
                        r->io.textures.size(), r->spirv.size());
    }
    for (int stage = 0; stage < 3; ++stage) {
        const Totals& t = stage == 2 ? ct : totals[stage];
        if (stage == 2)
            std::printf("compute: %u programs, %u translated", t.programs, t.translated), std::printf(validate ? ", %u pass spirv-val\n" : "\n", t.valid);
        if (stage == 2) {
            std::vector<std::pair<unsigned, std::string>> order;
            for (const auto& [m, c] : t.failures)
                order.emplace_back(c, m);
            std::sort(order.rbegin(), order.rend());
            for (size_t i = 0; i < order.size() && i < top; ++i)
                std::printf("  %5u  %s\n", order[i].first, order[i].second.c_str());
            continue;
        }
        std::printf("%s: %u programs, %u translated", stage == 0 ? "pixel" : "vertex", t.programs, t.translated);
        if (validate)
            std::printf(", %u pass spirv-val", t.valid);
        std::printf("\n");
        for (const auto& [n, c] : t.textures)
            std::printf("  translated with %zu texture pair(s): %u\n", n, c);
        std::vector<std::pair<unsigned, std::string>> order;
        for (const auto& [m, c] : t.failures)
            order.emplace_back(c, m);
        std::sort(order.rbegin(), order.rend());
        for (size_t i = 0; i < order.size() && i < top; ++i)
            std::printf("  %5u  %s\n", order[i].first, order[i].second.c_str());
    }
    return 0;
}
