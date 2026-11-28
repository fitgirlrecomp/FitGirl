// Test helpers for the RDNA2 frontend: assemble RDNA2 text with llvm-mc (gfx1030, the oracle
// assembler) into instruction words.
#pragma once

#include <harness/process.hpp>

#include <doctest/doctest.h>

#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace rdna_test {

// Words of `text` assembled by llvm-mc-19 into an object (so branches to labels are resolved)
// and extracted with llvm-objcopy-19; nullopt when the tools cannot be run (the caller skips);
// an assembly error fails the test.
inline std::optional<std::vector<uint32_t>> assemble(const std::string& text, bool wave64 = false) {
    namespace fs = std::filesystem;
    const std::string stem =
        (fs::temp_directory_path() / ("rdna-asm-" + std::to_string(::getpid()))).string();
    {
        std::ofstream(stem + ".s") << text;
    }
    std::vector<std::string> as{"llvm-mc-19", "-arch=amdgcn", "-mcpu=gfx1030", "-filetype=obj",
                                "-o",         stem + ".o",    stem + ".s"};
    if (wave64)
        as.push_back("-mattr=+wavefrontsize64");
    auto r = harness::process::run_capture(as, std::chrono::seconds(60));
    if (!r) {
        fs::remove(stem + ".s");
        return std::nullopt;
    }
    REQUIRE_MESSAGE(r->exit_code == 0, "llvm-mc could not assemble the test program");
    const std::vector<std::string> cp{"llvm-objcopy-19",      "-O",        "binary",
                                      "--only-section=.text", stem + ".o", stem + ".bin"};
    auto c = harness::process::run_capture(cp, std::chrono::seconds(60));
    REQUIRE_MESSAGE((c && c->exit_code == 0), "llvm-objcopy failed");
    std::ifstream f(stem + ".bin", std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(f)), {});
    for (const char* ext : {".s", ".o", ".bin"})
        fs::remove(stem + ext);
    std::vector<uint32_t> words(bytes.size() / 4);
    std::memcpy(words.data(), bytes.data(), words.size() * 4);
    return words;
}

} // namespace rdna_test
