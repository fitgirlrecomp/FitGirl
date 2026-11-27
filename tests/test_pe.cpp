#include <harness/json.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <loader/mapped_file.hpp>
#include <loader/pe.hpp>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "inventory.hpp"

namespace fs = std::filesystem;
namespace pe = loader::pe;

namespace {

const fs::path fixtures = HARNESS_PE_FIXTURES;

std::vector<std::byte> load(const std::string& name) {
    auto f = loader::MappedFile::open(fixtures / name);
    REQUIRE_MESSAGE(f.has_value(), (f ? "" : f.error().message));
    const auto b = f->bytes();
    return {b.begin(), b.end()};
}

pe::Image parse_ok(std::span<const std::byte> bytes) {
    auto img = pe::parse(bytes);
    REQUIRE_MESSAGE(img.has_value(), (img ? "" : img.error().message));
    return std::move(*img);
}

std::string parse_error(std::span<const std::byte> bytes) {
    auto img = pe::parse(bytes);
    REQUIRE_FALSE(img.has_value());
    return img.error().message;
}

std::uint32_t get32(const std::vector<std::byte>& b, std::size_t off) {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        v |= std::uint32_t{std::to_integer<std::uint8_t>(b.at(off + i))} << (8 * i);
    }
    return v;
}

void put16(std::vector<std::byte>& b, std::size_t off, std::uint16_t v) {
    b.at(off) = static_cast<std::byte>(v & 0xFF);
    b.at(off + 1) = static_cast<std::byte>(v >> 8);
}

void put32(std::vector<std::byte>& b, std::size_t off, std::uint32_t v) {
    for (std::size_t i = 0; i < 4; ++i) {
        b.at(off + i) = static_cast<std::byte>((v >> (8 * i)) & 0xFF);
    }
}

struct Layout {
    std::size_t pe = 0;
    std::size_t optional = 0;
    std::size_t sections = 0;
    std::size_t directory(pe::Dir d) const {
        return optional + 112 + (8 * static_cast<std::size_t>(d));
    }
    std::size_t section(std::size_t index) const { return sections + (40 * index); }
};

Layout layout(const std::vector<std::byte>& b) {
    Layout l;
    l.pe = get32(b, 0x3C);
    l.optional = l.pe + 24;
    const auto opt_size = static_cast<std::size_t>(get32(b, l.pe + 20) & 0xFFFF);
    l.sections = l.optional + opt_size;
    return l;
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

const pe::Section& section_named(const pe::Image& img, const std::string& name) {
    const auto it = std::ranges::find(img.sections, name, &pe::Section::name);
    REQUIRE(it != img.sections.end());
    return *it;
}

std::string to_text(const harness::json::Value& v) {
    auto s = harness::json::serialize(v);
    REQUIRE(s.has_value());
    return *s;
}

} // namespace

TEST_SUITE("pe") {

    TEST_CASE("inspection windows cover the logical layout of all three fixtures") {
        for (const auto* name : {"fixexe.exe", "fixlib.dll", "fixaux.dll"}) {
            CAPTURE(name);
            const auto file = load(name);
            const auto img = parse_ok(file);
            // Odd window boundaries split headers, sections and alignment gaps.
            for (std::uint32_t start = 0; start < img.optional.size_of_image;) {
                const auto length = std::min(733U, img.optional.size_of_image - start);
                const auto window = pe::read_image_window(img, file, start, length);
                REQUIRE(window.has_value());
                REQUIRE(window->size() == length);
                for (std::uint32_t i = 0; i < length; ++i) {
                    const auto offset = pe::rva_to_offset(img, start + i, 1);
                    REQUIRE(window->at(i) == (offset ? file.at(*offset) : std::byte{0}));
                }
                start += length;
            }
        }
    }

    TEST_CASE("logical windows exclude raw padding and enforce exclusive upper bounds") {
        auto file = load("fixexe.exe");
        const auto img = parse_ok(file);
        const auto& text = section_named(img, ".text");
        REQUIRE(text.virtual_size < text.size_of_raw_data);
        const auto last_raw = text.pointer_to_raw_data + text.virtual_size - 1;
        file.at(last_raw) = std::byte{0x41};
        file.at(last_raw + 1) = std::byte{0x42};
        const auto tail =
            pe::read_image_window(img, file, text.virtual_address + text.virtual_size - 1, 2);
        REQUIRE(tail.has_value());
        CHECK(tail.value() == std::vector<std::byte>{std::byte{0x41}, std::byte{0}});
        const auto end = img.optional.size_of_image;
        CHECK(pe::read_image_window(img, file, end, 0).has_value());
        CHECK_FALSE(pe::read_image_window(img, file, end, 1).has_value());
        CHECK_FALSE(pe::read_image_window(img, file, UINT32_MAX, 2).has_value());
        CHECK_FALSE(pe::read_image_window(img, file, 0, pe::max_inspection_window + 1).has_value());
        file.pop_back();
        CHECK_FALSE(pe::read_image_window(img, file, 0, 1).has_value());
    }

    TEST_CASE("DIR64 locations have the same image-relative values at two linker bases") {
        const auto file = load("fixexe.exe");
        const auto alternate = load("altbase/fixexe.exe");
        const auto original = parse_ok(file);
        const auto other = parse_ok(alternate);
        REQUIRE(original.optional.image_base != other.optional.image_base);
        REQUIRE(original.relocations.status == pe::TableStatus::ok);
        REQUIRE(other.relocations.status == pe::TableStatus::ok);
        const auto& entries = original.relocations.value.entries;
        REQUIRE(original.relocations.value.count_by_type.at(10) > 0);
        REQUIRE(entries.size() == other.relocations.value.entries.size());
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries.at(i);
            REQUIRE(entry.type == other.relocations.value.entries.at(i).type);
            REQUIRE(entry.rva == other.relocations.value.entries.at(i).rva);
            if (entry.type != 10) {
                continue;
            }
            const auto read_pointer = [&](const pe::Image& image, const auto& input) {
                const auto window = pe::read_image_window(image, input, entry.rva, 8);
                REQUIRE(window.has_value());
                return (std::uint64_t{get32(*window, 4)} << 32U) | get32(*window, 0);
            };
            CAPTURE(entry.rva);
            CHECK(read_pointer(original, file) - original.optional.image_base ==
                  read_pointer(other, alternate) - other.optional.image_base);
        }
    }

    TEST_CASE("fixexe.exe: headers and sections") {
        const auto bytes = load("fixexe.exe");
        const auto img = parse_ok(bytes);
        CHECK(img.file.machine == pe::machine_amd64);
        CHECK(img.optional.magic == pe::magic_pe32plus);
        CHECK(img.optional.image_base == 0x140000000ULL);
        CHECK(img.sections.size() == img.file.number_of_sections);
        CHECK(img.diagnostics.empty());

        const auto& data = section_named(img, ".data");
        // 8 KiB array merged from .bss: the mapped extent exceeds the file-backed bytes.
        CHECK(data.virtual_size >= 8192);
        CHECK(data.file_backed_size() == data.size_of_raw_data);
        CHECK(data.zero_tail() == data.virtual_size - data.size_of_raw_data);
        CHECK(data.zero_tail() > 4096);
        CHECK(section_named(img, ".text").zero_tail() == 0);

        const auto* entry = img.section_for_rva(img.optional.address_of_entry_point);
        REQUIRE(entry != nullptr);
        CHECK(entry->name == ".text");
    }

    TEST_CASE("fixexe.exe: imports by name and by ordinal, delay import") {
        const auto img = parse_ok(load("fixexe.exe"));
        REQUIRE(img.imports.status == pe::TableStatus::ok);
        REQUIRE(img.imports.value.size() == 1);
        const auto& m = img.imports.value.front();
        CHECK(m.dll == "fixlib.dll");
        REQUIRE(m.symbols.size() == 3);
        std::vector<std::string> names;
        std::optional<std::uint16_t> ordinal;
        for (const auto& s : m.symbols) {
            if (s.ordinal) {
                ordinal = s.ordinal;
                CHECK(s.name.empty());
            } else {
                names.push_back(s.name);
            }
            CHECK(s.thunk_rva >= m.address_table_rva);
        }
        std::ranges::sort(names);
        CHECK(names == std::vector<std::string>{"add", "scale"});
        REQUIRE(ordinal.has_value());
        CHECK(*ordinal == 3);

        REQUIRE(img.delay_imports.status == pe::TableStatus::ok);
        REQUIRE(img.delay_imports.value.size() == 1);
        const auto& d = img.delay_imports.value.front();
        CHECK(d.dll == "fixaux.dll");
        CHECK((d.attributes & 1U) == 1U);
        REQUIRE(d.symbols.size() == 1);
        CHECK(d.symbols.front().name == "aux_value");
    }

    TEST_CASE("fixexe.exe: exports, relocations, TLS, exception table") {
        const auto img = parse_ok(load("fixexe.exe"));
        REQUIRE(img.exports.status == pe::TableStatus::ok);
        REQUIRE(img.exports.value.symbols.size() == 1);
        CHECK(img.exports.value.symbols.front().name ==
              std::optional<std::string>("fixture_export"));

        REQUIRE(img.relocations.status == pe::TableStatus::ok);
        CHECK(img.relocations.value.count_by_type.at(10) > 0); // DIR64
        for (const auto& r : img.relocations.value.entries) {
            CHECK(r.rva < img.optional.size_of_image);
        }

        REQUIRE(img.tls.status == pe::TableStatus::ok);
        const auto& tls = img.tls.value;
        CHECK(tls.size_of_zero_fill == 64);
        CHECK(tls.end_of_raw_data >= tls.start_of_raw_data);
        REQUIRE(tls.callbacks.size() == 1);
        const auto cb_rva =
            static_cast<std::uint32_t>(tls.callbacks.front() - img.optional.image_base);
        const auto* cb_section = img.section_for_rva(cb_rva);
        REQUIRE(cb_section != nullptr);
        CHECK(cb_section->name == ".text");

        REQUIRE(img.exceptions.status == pe::TableStatus::ok);
        CHECK(img.exceptions.value.entries > 0);
        CHECK(img.exceptions.value.sorted);
        CHECK(img.exceptions.value.invalid_ranges == 0);
    }

    TEST_CASE("fixlib.dll: no import table; NONAME and forwarder exports") {
        const auto img = parse_ok(load("fixlib.dll"));
        CHECK(img.imports.status == pe::TableStatus::absent);
        CHECK(img.delay_imports.status == pe::TableStatus::absent);
        CHECK(img.tls.status == pe::TableStatus::absent);
        REQUIRE(img.exports.status == pe::TableStatus::ok);
        const auto& e = img.exports.value;
        CHECK(e.dll_name == "fixlib.dll");
        REQUIRE(e.symbols.size() == 4);
        CHECK(e.symbols.at(0).name == std::optional<std::string>("add"));
        CHECK(e.symbols.at(1).name == std::optional<std::string>("scale"));
        CHECK(e.symbols.at(2).ordinal == e.ordinal_base + 2);
        CHECK_FALSE(e.symbols.at(2).name.has_value());
        CHECK_FALSE(e.symbols.at(2).forwarder.has_value());
        CHECK(e.symbols.at(3).name == std::optional<std::string>("forwarded"));
        CHECK(e.symbols.at(3).forwarder == std::optional<std::string>("fixother.target_fn"));
    }

    TEST_CASE("inventory is deterministic") {
        const auto bytes = load("fixexe.exe");
        const inspector::Input in{.path = "fixexe.exe", .size = bytes.size(), .sha256 = "x"};
        const auto a = to_text(inspector::inventory(in, parse_ok(bytes), {}));
        const auto copy = bytes;
        const auto b = to_text(inspector::inventory(in, parse_ok(copy), {}));
        CHECK(a == b);
        CHECK(contains(a, std::string(inspector::schema)));
    }

    TEST_CASE("truncated files") {
        const auto bytes = load("fixexe.exe");
        const auto l = layout(bytes);
        const std::span<const std::byte> all(bytes);

        CHECK(contains(parse_error(all.first(63)), "DOS header needs 64"));
        CHECK(contains(parse_error(all.first(l.pe + 10)), "NT headers"));
        CHECK(contains(parse_error(all.first(l.optional + 50)), "optional header"));
        CHECK(contains(parse_error(all.first(l.sections + 20)), "section table"));
        // Cut inside the raw data of the last section.
        CHECK(contains(parse_error(all.first(bytes.size() - 100)), "exceeds file size"));
    }

    TEST_CASE("unsupported architecture and format") {
        auto bytes = load("fixexe.exe");
        const auto l = layout(bytes);

        auto i386 = bytes;
        put16(i386, l.pe + 4, 0x014C);
        CHECK(contains(parse_error(i386), "unsupported machine 0x014c"));

        auto arm64 = bytes;
        put16(arm64, l.pe + 4, 0xAA64);
        CHECK(contains(parse_error(arm64), "unsupported machine 0xaa64"));

        auto pe32 = bytes;
        put16(pe32, l.optional, 0x10B);
        CHECK(contains(parse_error(pe32), "(PE32)"));

        auto mz = bytes;
        put16(mz, 0, 0x0000);
        CHECK(contains(parse_error(mz), "MZ"));

        auto sig = bytes;
        put32(sig, l.pe, 0x0000);
        CHECK(contains(parse_error(sig), "PE\\0\\0"));
    }

    TEST_CASE("invalid bounds") {
        const auto bytes = load("fixexe.exe");
        const auto l = layout(bytes);

        auto past_image = bytes;
        put32(past_image, l.section(1) + 12, 0x7FFF0000); // VirtualAddress of section 2
        CHECK(contains(parse_error(past_image), "exceeds SizeOfImage"));

        auto overlap = bytes;
        put32(overlap, l.section(1) + 12, get32(bytes, l.section(0) + 12));
        CHECK(contains(parse_error(overlap), "before the end of the previous section"));

        auto raw = bytes;
        put32(raw, l.section(0) + 20, 0x7FFFFF00); // PointerToRawData of section 1
        CHECK(contains(parse_error(raw), "raw data"));

        auto lfanew = bytes;
        put32(lfanew, 0x3C, 0xFFFFFFF0);
        CHECK(contains(parse_error(lfanew), "e_lfanew"));
    }

    TEST_CASE("missing and malformed tables are isolated") {
        const auto bytes = load("fixexe.exe");
        const auto l = layout(bytes);

        auto no_imports = bytes;
        put32(no_imports, l.directory(pe::Dir::imports), 0);
        put32(no_imports, l.directory(pe::Dir::imports) + 4, 0);
        const auto a = parse_ok(no_imports);
        CHECK(a.imports.status == pe::TableStatus::absent);
        CHECK(a.exports.status == pe::TableStatus::ok);
        CHECK(inspector::tables_ok(a));

        auto bad_imports = bytes;
        put32(bad_imports, l.directory(pe::Dir::imports), 0x7FFF0000);
        const auto b = parse_ok(bad_imports);
        CHECK(b.imports.status == pe::TableStatus::invalid);
        CHECK(contains(b.imports.error, "not file-backed"));
        CHECK(b.relocations.status == pe::TableStatus::ok);
        CHECK(b.tls.status == pe::TableStatus::ok);
        CHECK_FALSE(inspector::tables_ok(b));

        // Odd SizeOfBlock in the first base relocation block.
        const auto img = parse_ok(bytes);
        const auto& dir = img.directory(pe::Dir::base_relocations);
        const auto off = pe::rva_to_offset(img, dir.rva, 8);
        REQUIRE(off.has_value());
        auto bad_reloc = bytes;
        put32(bad_reloc, static_cast<std::size_t>(*off) + 4, 9);
        const auto c = parse_ok(bad_reloc);
        CHECK(c.relocations.status == pe::TableStatus::invalid);
        CHECK(contains(c.relocations.error, "SizeOfBlock 9"));
        CHECK(c.imports.status == pe::TableStatus::ok);

        // TLS callback array pointing below the image base.
        const auto& tdir = img.directory(pe::Dir::tls);
        const auto toff = pe::rva_to_offset(img, tdir.rva, 40);
        REQUIRE(toff.has_value());
        auto bad_tls = bytes;
        put32(bad_tls, static_cast<std::size_t>(*toff) + 24, 0x1000);
        put32(bad_tls, static_cast<std::size_t>(*toff) + 28, 0);
        const auto d = parse_ok(bad_tls);
        CHECK(d.tls.status == pe::TableStatus::invalid);
        CHECK(contains(d.tls.error, "outside the image"));
    }

    TEST_CASE("names read from the IAT when OriginalFirstThunk is 0") {
        const auto bytes = load("fixexe.exe");
        const auto img = parse_ok(bytes);
        const auto& dir = img.directory(pe::Dir::imports);
        const auto off = pe::rva_to_offset(img, dir.rva, 20);
        REQUIRE(off.has_value());
        auto no_ilt = bytes;
        put32(no_ilt, static_cast<std::size_t>(*off), 0);
        const auto a = parse_ok(no_ilt);
        REQUIRE(a.imports.status == pe::TableStatus::ok);
        CHECK(a.imports.value.front().lookup_table_rva == 0);
        CHECK(a.imports.value.front().symbols.size() == img.imports.value.front().symbols.size());
    }

    TEST_CASE("reserved bits in an import thunk invalidate only the import table") {
        const auto bytes = load("fixexe.exe");
        const auto img = parse_ok(bytes);
        const auto& m = img.imports.value.front();
        const auto off = pe::rva_to_offset(img, m.lookup_table_rva, 8);
        REQUIRE(off.has_value());
        auto bad = bytes;
        put32(bad, static_cast<std::size_t>(*off) + 4, 0x40000000); // bits 62..32 of thunk 0
        const auto a = parse_ok(bad);
        CHECK(a.imports.status == pe::TableStatus::invalid);
        CHECK(contains(a.imports.error, "reserved bits"));
        CHECK(a.delay_imports.status == pe::TableStatus::ok);
    }

} // TEST_SUITE
