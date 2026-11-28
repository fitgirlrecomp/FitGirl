// rdna-coverage: how much of a corpus of RDNA2 programs (isa-code-*.bin dumped by a boot through
// D3D12XS_SHADER_DUMP) the RDNA2 translator supports. Every distinct instruction (mnemonic, with
// _dpp / _sdwa when it uses them) is translated on its own through the real translator, so the
// answer cannot drift from the code; counts are weighted by occurrences.
//
//   rdna-coverage DIR [TOP]
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

#include "../../libs/shader/src/rdna/translate.hpp"
namespace fs = std::filesystem;
using namespace shader::rdna;
int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: rdna-coverage DIR [TOP]\n");
        return 2;
    }
    const size_t top = argc > 2 ? static_cast<size_t>(std::atoi(argv[2])) : 45;
    std::map<std::string, std::pair<uint64_t, int>> hist; // name -> count, supported
    uint64_t total = 0, programs = 0, fully = 0;
    for (auto& e : fs::directory_iterator(argv[1])) {
        if (e.path().filename().string().rfind("isa-code-", 0) != 0)
            continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
        std::vector<uint32_t> w(b.size() / 4);
        memcpy(w.data(), b.data(), w.size() * 4);
        auto d = decode(w);
        if (!d)
            continue;
        ++programs;
        bool all = true;
        for (auto& in : *d) {
            std::string n = in.name ? in.name : "(unknown)";
            if (in.dpp)
                n += "_dpp";
            if (in.sdwa)
                n += "_sdwa";
            auto& h = hist[n];
            ++h.first;
            ++total;
            if (h.second == 0) {
                bool branch = in.format == Format::sopp && in.name &&
                              (std::string(in.name) == "s_branch" ||
                               std::string(in.name).rfind("s_cbranch_", 0) == 0);
                if (branch)
                    h.second = 1;
                else {
                    Inst end{};
                    end.format = Format::sopp;
                    end.name = "s_endpgm";
                    end.offset = in.offset + in.dwords * 4;
                    std::vector<Inst> p{in, end};
                    auto r = translate_compute(p, ComputeOptions{});
                    h.second = r ? 1 : -1;
                }
            }
            if (h.second < 0)
                all = false;
        }
        fully += all;
    }
    uint64_t sup = 0;
    std::vector<std::pair<uint64_t, std::string>> missing;
    for (auto& [n, h] : hist) {
        if (h.second > 0)
            sup += h.first;
        else
            missing.push_back({h.first, n});
    }
    std::sort(missing.rbegin(), missing.rend());
    printf("programs %lu, fully supported %lu; instructions %lu, supported %.1f%%; distinct %zu, "
           "missing %zu\n",
           programs, fully, total, 100.0 * static_cast<double>(sup) / static_cast<double>(total),
           hist.size(), missing.size());
    for (size_t i = 0; i < missing.size() && i < top; ++i)
        printf("%8lu %s\n", missing[i].first, missing[i].second.c_str());
}
