// Phase 1, executable inspection: deterministic JSON inventory of a PE32+ (AMD64) image.
//
//   executable-inspector [--relocations] [--read-rva RVA SIZE] [--output FILE] IMAGE
//
// Reads IMAGE through a read-only mapping and never modifies it. Output goes to stdout, or
// to FILE, which must not exist yet (created with O_EXCL, mode 0444).
// Exit codes: 0 ok, 1 headers invalid or I/O error (an error inventory is still printed when
// the file could be read), 2 usage, 3 inventory produced but at least one table is invalid.

#include <harness/error.hpp>
#include <harness/fd.hpp>
#include <harness/json.hpp>
#include <harness/record.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <iterator>
#include <loader/mapped_file.hpp>
#include <loader/pe.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "inventory.hpp"

namespace {

namespace fs = std::filesystem;

constexpr std::string_view usage =
    "usage: executable-inspector [--relocations] [--read-rva RVA SIZE] [--output FILE] IMAGE\n";

struct Window {
    std::uint32_t rva;
    std::uint32_t length;
};

struct Options {
    fs::path image;
    std::optional<fs::path> output;
    inspector::Options inventory;
    std::optional<Window> window;
    bool help = false;
};

void print(std::FILE* f, std::string_view s) {
    static_cast<void>(std::fwrite(s.data(), 1, s.size(), f));
}

std::optional<std::uint32_t> number(std::string_view text) {
    const bool hex = text.starts_with("0x") || text.starts_with("0X");
    if (hex) {
        text.remove_prefix(2);
    }
    std::uint32_t value = 0;
    const auto* begin = text.data();
    const auto* end = begin + text.size();
    const auto parsed = std::from_chars(begin, end, value, hex ? 16 : 10);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        return std::nullopt;
    }
    return value;
}

harness::Result<Options> parse_args(std::span<char* const> argv) {
    Options o;
    bool have_image = false;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        const std::string_view a = argv[i];
        if (a == "--output") {
            if (i + 1 >= argv.size()) {
                return harness::fail("--output needs a value");
            }
            o.output = argv[++i];
        } else if (a == "--relocations") {
            o.inventory.relocation_entries = true;
        } else if (a == "--read-rva") {
            if (o.window || i + 2 >= argv.size()) {
                return harness::fail("expected one --read-rva RVA SIZE");
            }
            const auto rva = number(argv[i + 1]);
            const auto length = number(argv[i + 2]);
            if (!rva || !length || *length > loader::pe::max_inspection_window) {
                return harness::fail("expected unsigned RVA and length (up to 65536 bytes)");
            }
            o.window = Window{.rva = *rva, .length = *length};
            i += 2;
        } else if (a == "--help" || a == "-h") {
            o.help = true;
        } else if (!a.empty() && a.front() == '-') {
            return harness::fail(std::format("unknown option \"{}\"", a));
        } else if (have_image) {
            return harness::fail("exactly one IMAGE is accepted");
        } else {
            o.image = a;
            have_image = true;
        }
    }
    if (!have_image && !o.help) {
        return harness::fail("missing IMAGE");
    }
    return o;
}

harness::Result<void> write_new_file(const fs::path& path, std::string_view text) {
    harness::UniqueFd fd(::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0444));
    if (!fd) {
        return harness::fail_errno(std::format("create {}", path.string()), errno);
    }
    std::size_t done = 0;
    while (done < text.size()) {
        const ::ssize_t n = ::write(fd.get(), text.data() + done, text.size() - done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return harness::fail_errno(std::format("write {}", path.string()), errno);
        }
        done += static_cast<std::size_t>(n);
    }
    if (fd.close() != 0) {
        return harness::fail_errno(std::format("close {}", path.string()), errno);
    }
    return {};
}

harness::Result<void> emit(const Options& opt, const harness::json::Value& v) {
    auto text = harness::json::serialize(v);
    if (!text) {
        return std::unexpected(text.error());
    }
    text->push_back('\n');
    if (opt.output) {
        return write_new_file(*opt.output, *text);
    }
    if (std::fwrite(text->data(), 1, text->size(), stdout) != text->size() ||
        std::fflush(stdout) != 0) {
        return harness::fail("writing to stdout failed");
    }
    return {};
}

int run(std::span<char* const> argv) {
    auto opt = parse_args(argv);
    if (!opt) {
        print(stderr, std::format("executable-inspector: {}\n{}", opt.error().message, usage));
        return 2;
    }
    if (opt->help) {
        print(stdout, usage);
        return 0;
    }

    auto file = loader::MappedFile::open(opt->image);
    if (!file) {
        print(stderr, std::format("executable-inspector: {}\n", file.error().message));
        return 1;
    }
    auto digest = harness::record::sha256_file(opt->image);
    if (!digest) {
        print(stderr, std::format("executable-inspector: {}\n", digest.error().message));
        return 1;
    }
    const inspector::Input input{
        .path = opt->image.string(), .size = file->bytes().size(), .sha256 = *digest};

    const auto image = loader::pe::parse(file->bytes());
    if (!image) {
        print(stderr,
              std::format("executable-inspector: {}: {}\n", input.path, image.error().message));
        auto written = emit(*opt, inspector::failure(input, image.error().message));
        if (!written) {
            print(stderr, std::format("executable-inspector: {}\n", written.error().message));
        }
        return 1;
    }
    auto report = inspector::inventory(input, *image, opt->inventory);
    if (const auto window = opt->window; window.has_value()) {
        const auto [rva, length] = *window;
        const auto bytes = loader::pe::read_image_window(*image, file->bytes(), rva, length);
        if (!bytes) {
            print(stderr, std::format("executable-inspector: {}\n", bytes.error().message));
            return 1;
        }
        std::string hex;
        hex.reserve(2 * bytes->size());
        for (const auto byte : *bytes) {
            std::format_to(std::back_inserter(hex), "{:02x}", std::to_integer<unsigned>(byte));
        }
        report.set("image_window", harness::json::Value::object()
                                       .set("rva", rva)
                                       .set("size", length)
                                       .set("hex", std::move(hex)));
    }
    auto written = emit(*opt, report);
    if (!written) {
        print(stderr, std::format("executable-inspector: {}\n", written.error().message));
        return 1;
    }
    if (!inspector::tables_ok(*image)) {
        print(stderr, std::format("executable-inspector: {}: at least one table is invalid; see "
                                  "the inventory\n",
                                  input.path));
        return 3;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) try {
    return run(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
} catch (const std::exception& error) {
    static_cast<void>(std::fprintf(stderr, "executable-inspector: %s\n", error.what()));
    return 1;
}
