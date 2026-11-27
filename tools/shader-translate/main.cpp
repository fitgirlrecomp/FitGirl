// shader-translate: translates shader blobs to SPIR-V with libs/shader (ADR-0006).
//
//   shader-translate [--out DIR] [--validate] [--quiet] FILE...
//
// For each file: detected format, container parts, result (SPIR-V size or the frontend's error).
// --out writes <basename>.spv; --validate runs `spirv-val --target-env vulkan1.3` on the result.
// Last line: `summary files=N translated=T failed=F invalid=V`. Exit 0 only when every file
// translated (and validated, with --validate).
#include <harness/process.hpp>
#include <shader/translate.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    std::string out_dir;
    bool validate = false, quiet = false;
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--out" && i + 1 < argc)
            out_dir = argv[++i];
        else if (a == "--validate")
            validate = true;
        else if (a == "--quiet")
            quiet = true;
        else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "usage: shader-translate [--out DIR] [--validate] [--quiet] FILE...\n");
            return 2;
        } else
            files.push_back(a);
    }
    if (validate && out_dir.empty())
        out_dir = (fs::temp_directory_path() / "shader-translate").string();
    if (!out_dir.empty())
        fs::create_directories(out_dir);

    unsigned translated = 0, failed = 0, invalid = 0;
    for (const auto& path : files) {
        std::ifstream in(path, std::ios::binary);
        std::vector<char> raw((std::istreambuf_iterator<char>(in)), {});
        const auto blob = std::as_bytes(std::span(raw));
        const shader::ContainerInfo info = shader::inspect(blob);
        std::string parts;
        for (const auto& p : info.parts)
            parts += (parts.empty() ? "" : ",") + p;
        auto result = shader::translate(blob, shader::Options{});
        const std::string base = fs::path(path).filename().string();
        if (!result) {
            ++failed;
            std::printf("FAIL  %s format=%s parts=%s: %s\n", base.c_str(), shader::name(info.format),
                        parts.c_str(), result.error().message.c_str());
            continue;
        }
        ++translated;
        std::string status = "ok";
        if (!out_dir.empty()) {
            const fs::path spv = fs::path(out_dir) / (fs::path(path).stem().string() + ".spv");
            std::ofstream o(spv, std::ios::binary);
            o.write(reinterpret_cast<const char*>(result->words.data()),
                    static_cast<std::streamsize>(result->words.size() * 4));
            o.close();
            if (validate) {
                const std::vector<std::string> cmd{"spirv-val", "--target-env", "vulkan1.3", spv.string()};
                auto r = harness::process::run_capture(cmd, std::chrono::seconds(60));
                if (!r || r->exit_code != 0) {
                    ++invalid;
                    status = "INVALID (spirv-val " + spv.string() + ")";
                }
            }
        }
        if (!quiet || status != "ok")
            std::printf("%-5s %s format=%s spirv_bytes=%zu entry=%s\n", status == "ok" ? "ok" : "BAD",
                        base.c_str(), shader::name(info.format), result->words.size() * 4,
                        status == "ok" ? result->entry_point.c_str() : status.c_str());
    }
    std::printf("summary files=%zu translated=%u failed=%u invalid=%u\n", files.size(), translated,
                failed, invalid);
    return failed == 0 && invalid == 0 ? 0 : 1;
}
