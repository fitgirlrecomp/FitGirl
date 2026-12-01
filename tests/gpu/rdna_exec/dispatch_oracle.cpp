// dispatch-oracle: the CPU reference of the d3d12_xs ISA Dispatch test (RAI-14,
// dispatch_test.c). Runs a title-ABI compute kernel (dispatch_w32.s / dispatch_w64.s, assembled)
// through the interpreter (run_workgroup: shared LDS, s_barrier, partial waves) over the test's
// grid, checks the result against the kernel's closed form, and writes a C header with what the
// PE fixture needs: the code, its register blob a and metadata blob (the title's layouts,
// pipeline.cpp), the input values and the interpreter's outputs. The fixture compares the GPU's
// outputs with these words exactly, so the test is GPU == interpreter (== closed form here).
//
//   dispatch-oracle OUT.h NAME CODE.bin [--wave64] ...   (one NAME CODE.bin [--wave64] per kernel)
//
// Exit 1 when the interpreter fails or disagrees with the closed form (nothing is written).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../../../libs/shader/src/rdna/decode.hpp"
#include "../../../libs/shader/src/rdna/interp.hpp"

namespace {

// The test's shape (dispatch_test.c uses the same numbers through the header).
constexpr uint32_t kLocal[3] = {8, 5, 2}, kThreads = 80, kGroups = 2, kLdsBytes = 1024;
constexpr uint32_t kElems = kThreads * kGroups;
// Interpreter addresses (any: the kernel's results do not depend on them).
constexpr uint64_t kTable = 0x1000, kOut = 0x10000, kIn = 0x20000, kImage = 0x30000, kEnd = 0x40000;

uint32_t input(uint32_t g) { // also in the header (dispatch_input), for the fixture
    return ((g * 0x9e3779b9u) >> 8) ^ g;
}

void v_sharp(uint32_t* w, uint64_t base, uint32_t bytes) {
    w[0] = static_cast<uint32_t>(base);
    w[1] = static_cast<uint32_t>(base >> 32) & 0xffff; // stride 0: records count bytes
    w[2] = bytes;
    w[3] = 0x3002403c; // dst_sel XYZW, 32_FLOAT, OOB_SELECT 3 (raw: offset + size <= records)
}
void t_sharp(uint32_t* w, uint64_t base, uint32_t width, uint32_t height) {
    const uint64_t a = base >> 8;
    w[0] = static_cast<uint32_t>(a);
    w[1] = static_cast<uint32_t>((a >> 32) & 0xff) | (20u << 20) | (((width - 1) & 3) << 30); // 32_UINT
    w[2] = ((width - 1) >> 2) | ((height - 1) << 14);
    w[3] = (4u | (5u << 3) | (6u << 6) | (7u << 9)) | (9u << 28); // dst_sel XYZW, SW mode 0, 2D
    w[4] = w[5] = w[6] = w[7] = 0;
}

struct Kernel {
    std::string name;
    std::vector<uint32_t> code;
    bool wave64 = false;
    std::vector<uint32_t> out, image;
};

bool run(Kernel& k) {
    auto program = shader::rdna::decode(k.code);
    if (!program) {
        std::fprintf(stderr, "%s: decode failed\n", k.name.c_str());
        return false;
    }
    std::vector<uint8_t> mem(kEnd, 0);
    auto put = [&](uint64_t at, const uint32_t* w, unsigned n) { std::memcpy(&mem[at], w, n * 4); };
    uint32_t d[8];
    v_sharp(d, kOut, kElems * 32);
    put(kTable + 0x00, d, 4);
    v_sharp(d, kIn, kElems * 4);
    put(kTable + 0x20, d, 4);
    t_sharp(d, kImage, kThreads, kGroups);
    put(kTable + 0x40, d, 8);
    for (uint32_t g = 0; g < kElems; ++g) {
        const uint32_t v = input(g);
        std::memcpy(&mem[kIn + 4 * g], &v, 4);
    }
    shader::rdna::Memory m{
        [&](uint64_t a, void* out, uint32_t b) {
            if (a + b > mem.size())
                return false;
            std::memcpy(out, &mem[a], b);
            return true;
        },
        [&](uint64_t a, const void* in, uint32_t b) {
            if (a + b > mem.size())
                return false;
            std::memcpy(&mem[a], in, b);
            return true;
        },
        {},
        {}};
    const unsigned lanes = k.wave64 ? 64 : 32;
    const uint32_t waves = (kThreads + lanes - 1) / lanes;
    for (uint32_t x = 0; x < kGroups; ++x) {
        std::vector<uint8_t> lds(kLdsBytes, 0);
        m.lds = lds.data();
        m.lds_bytes = kLdsBytes;
        std::vector<shader::rdna::Wave> ws(waves);
        for (uint32_t w = 0; w < waves; ++w) {
            auto& wv = ws[w];
            wv.lanes = lanes;
            wv.s[5] = static_cast<uint32_t>(kTable); // the table pointer (user SGPR 5)
            wv.s[6] = x;                             // workgroup x
            wv.s[7] = (w << 6) | waves;              // thread-group word
            uint64_t exec = 0;
            for (unsigned l = 0; l < lanes; ++l) {
                const uint32_t t = w * lanes + l;
                if (t < kThreads)
                    exec |= uint64_t{1} << l;
                wv.v[0][l] = t % kLocal[0];
                wv.v[1][l] = (t / kLocal[0]) % kLocal[1];
                wv.v[2][l] = t / (kLocal[0] * kLocal[1]);
            }
            wv.set_mask(shader::rdna::op::kExecLo, exec);
        }
        auto r = shader::rdna::run_workgroup(*program, ws, m);
        if (!r) {
            std::fprintf(stderr, "%s: interpreter at %u: %s\n", k.name.c_str(), r.error().offset,
                         r.error().message.c_str());
            return false;
        }
    }
    k.out.resize(kElems * 8);
    k.image.resize(kElems);
    std::memcpy(k.out.data(), &mem[kOut], k.out.size() * 4);
    std::memcpy(k.image.data(), &mem[kImage], k.image.size() * 4);
    // Closed form (dispatch_w32.s header).
    size_t bad = 0;
    for (uint32_t x = 0; x < kGroups; ++x) {
        uint32_t sum = 0, max = 0;
        for (uint32_t t = 0; t < kThreads; ++t) {
            sum += t;
            max = (t ^ 0x35) > max ? (t ^ 0x35) : max;
        }
        for (uint32_t t = 0; t < kThreads; ++t) {
            const uint32_t g = x * kThreads + t, j = (t + 37) % kThreads;
            const uint32_t want[8] = {3 * j + 1 + input(x * kThreads + j), sum, max, (j ^ 0x5a) & 0xff,
                                      (j * 257) & 0xffff, input(g), (t / lanes) << 6 | waves, t};
            for (unsigned i = 0; i < 8; ++i)
                if (k.out[8 * g + i] != want[i] && bad++ < 6)
                    std::fprintf(stderr, "out[%u] (g %u, k %u): interpreter 0x%08x, closed form 0x%08x\n",
                                 8 * g + i, g, i, k.out[8 * g + i], want[i]);
            if (k.image[g] != (input(g) ^ (t << 8)) && bad++ < 6)
                std::fprintf(stderr, "image[%u]: interpreter 0x%08x, closed form 0x%08x\n", g, k.image[g],
                             input(g) ^ (t << 8));
        }
    }
    if (bad != 0) {
        std::fprintf(stderr, "%s: interpreter differs from the closed form in %zu words\n", k.name.c_str(), bad);
        return false;
    }
    std::printf("%s: interpreter == closed form (%u workgroups of %u threads, wave%u)\n", k.name.c_str(),
                kGroups, kThreads, lanes);
    return true;
}

void words(std::FILE* f, const char* type, const std::string& name, const std::vector<uint32_t>& w) {
    std::fprintf(f, "static const %s %s[%zu] = {", type, name.c_str(), w.size());
    for (size_t i = 0; i < w.size(); ++i)
        std::fprintf(f, "%s0x%08xu", i == 0 ? "\n    " : i % 8 ? ", " : ",\n    ", w[i]);
    std::fprintf(f, "};\n");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: dispatch-oracle OUT.h NAME CODE.bin [--wave64] ...\n");
        return 2;
    }
    std::vector<Kernel> kernels;
    for (int i = 2; i < argc; ++i) {
        if (std::string(argv[i]) == "--wave64" && !kernels.empty()) {
            kernels.back().wave64 = true;
            continue;
        }
        if (i + 1 >= argc)
            return 2;
        Kernel k;
        k.name = argv[i];
        std::ifstream in(argv[++i], std::ios::binary);
        std::vector<char> b((std::istreambuf_iterator<char>(in)), {});
        if (b.empty() || b.size() % 4 != 0) {
            std::fprintf(stderr, "%s: no code\n", argv[i]);
            return 1;
        }
        k.code.resize(b.size() / 4);
        std::memcpy(k.code.data(), b.data(), b.size());
        kernels.push_back(std::move(k));
    }
    for (Kernel& k : kernels)
        if (!run(k))
            return 1;
    std::FILE* f = std::fopen(argv[1], "w");
    if (f == nullptr)
        return 1;
    std::fprintf(f, "/* generated by dispatch-oracle (tests/gpu/rdna_exec/dispatch_oracle.cpp) */\n");
    std::fprintf(f, "#define DISPATCH_THREADS %u\n#define DISPATCH_GROUPS %u\n#define DISPATCH_ELEMS %u\n", kThreads,
                 kGroups, kElems);
    std::fprintf(f, "static unsigned dispatch_input(unsigned g) { return ((g * 0x9e3779b9u) >> 8) ^ g; }\n");
    // The title's metadata layout: header, then 0x41 records {tag, kind, dword offset, register,
    // space, 0x105xx (xx: dwords), ~0, 0}, then a 0x43 record.
    const std::vector<uint32_t> meta = {0x403, 6 * 4 + 4 * 32 - 0x14, 0, 0, 0, 0,
                                        0x41, 0x303, 0, 6, 4, 0x10504, ~0u, 0,     // u6 out (V#)
                                        0x41, 0x300, 8, 0, 0, 0x10504, ~0u, 0,     // t0 in (V#)
                                        0x41, 0x303, 16, 7, 4, 0x10508, ~0u, 0,    // u7 image (T#)
                                        0x43, 0, 0, 0, 0, 0, 0, 0};
    words(f, "unsigned", "dispatch_meta", meta);
    for (const Kernel& k : kernels) {
        // Blob a: header, NUM_THREAD x | y << 16, z | CS_W32_EN (bit 20), RSRC1, RSRC2: USER_SGPR 6,
        // TGID_X_EN, TG_SIZE_EN, TIDIG_COMP_CNT 2, LDS_SIZE 2 (1024 bytes).
        const std::vector<uint32_t> a = {0x4005cf00, 0x6c090102, 0, kLocal[0] | kLocal[1] << 16,
                                         kLocal[2] | (k.wave64 ? 0u : 1u << 20), 0x402c0349,
                                         (6u << 1) | (1u << 7) | (1u << 10) | (2u << 11) | (2u << 15)};
        words(f, "unsigned", k.name + "_a", a);
        words(f, "unsigned", k.name + "_code", k.code);
        words(f, "unsigned", k.name + "_out", k.out);
        words(f, "unsigned", k.name + "_image", k.image);
    }
    std::fclose(f);
    return 0;
}
