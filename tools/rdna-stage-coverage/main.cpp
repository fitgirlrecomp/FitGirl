// rdna-stage-coverage: how many whole vertex / pixel programs of a corpus the RDNA2 frontend
// translates, with the options d3d12_xs uses, and (--validate) how many of those spirv-val accepts.
// Neither number says anything about execution: only the GPU tests verify that.
//
//   rdna-stage-coverage CORPUS_DIR MANIFEST_LOG [--validate] [--top N]
//
// CORPUS_DIR holds isa-code-<hash>.bin; MANIFEST_LOG has the runtime's "isa-manifest gfx" lines,
// which pair the code hashes of each pipeline (pixel stage first, then vertex). Output: aggregate
// counts and failure messages with offsets removed. Nothing is written.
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
        std::fprintf(stderr, "usage: rdna-stage-coverage CORPUS_DIR MANIFEST_LOG [--validate] [--top N]\n");
        return 2;
    }
    bool validate = false;
    size_t top = 12;
    for (int i = 3; i < argc; ++i) {
        if (std::string(argv[i]) == "--validate")
            validate = true;
        else if (std::string(argv[i]) == "--top" && i + 1 < argc)
            top = static_cast<size_t>(std::atoi(argv[++i]));
    }
    std::ifstream log(argv[2]);
    if (!log) {
        std::fprintf(stderr, "cannot read the manifest\n");
        return 2;
    }
    std::set<std::string> pixel, vertex;
    const std::regex code(" code=0x([0-9a-f]{16})");
    std::string line;
    while (std::getline(log, line)) {
        if (line.find("isa-manifest gfx") == std::string::npos)
            continue;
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
            o.user_sgprs = 13;
            o.push_offset = stage == 0 ? 16 : 0;
            o.va_table_spec_id = 100;
            auto r = translate_stage(*program, o);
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
    for (int stage = 0; stage < 2; ++stage) {
        const Totals& t = totals[stage];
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
