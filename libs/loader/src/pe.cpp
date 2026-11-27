#include <algorithm>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <loader/pe.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loader::pe {

namespace {

using harness::fail;
using harness::Result;

constexpr std::uint32_t scn_mem_execute = 0x20000000;
constexpr std::uint16_t dos_magic = 0x5A4D;        // "MZ"
constexpr std::uint32_t nt_signature = 0x4550;     // "PE\0\0"
constexpr std::uint32_t optional_fixed_size = 112; // PE32+ fields before the data directories
constexpr std::uint32_t section_header_size = 40;
constexpr std::uint32_t max_string = 4096;
constexpr std::uint32_t max_thunks = 1U << 16;
constexpr std::uint32_t max_descriptors = 1U << 12;
constexpr std::uint32_t max_tls_callbacks = 1U << 10;
constexpr std::uint64_t u32_max = std::numeric_limits<std::uint32_t>::max();

// Bounds-checked little-endian reads over the file image.
class Bytes {
public:
    explicit Bytes(std::span<const std::byte> data) noexcept : data_(data) {}

    [[nodiscard]] std::uint64_t size() const noexcept { return data_.size(); }
    [[nodiscard]] bool has(std::uint64_t offset, std::uint64_t len) const noexcept {
        return offset <= data_.size() && len <= data_.size() - offset;
    }
    // Precondition: has(offset, sizeof(T)).
    template <std::unsigned_integral T>
    [[nodiscard]] T le(std::uint64_t offset) const noexcept {
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            v |= std::uint64_t{std::to_integer<std::uint8_t>(data_[offset + i])} << (8 * i);
        }
        return static_cast<T>(v);
    }
    [[nodiscard]] std::span<const std::byte> view(std::uint64_t offset,
                                                  std::uint64_t len) const noexcept {
        return data_.subspan(offset, len);
    }

private:
    std::span<const std::byte> data_;
};

[[nodiscard]] std::string escape(std::span<const std::byte> bytes) {
    std::string out;
    out.reserve(bytes.size());
    for (const std::byte b : bytes) {
        const auto c = std::to_integer<std::uint8_t>(b);
        if (c == '\\') {
            out += "\\\\";
        } else if (c >= 0x20 && c < 0x7F) {
            out.push_back(static_cast<char>(c));
        } else {
            out += std::format("\\x{:02x}", c);
        }
    }
    return out;
}

// File-backed bytes available from `rva` to the end of its region (headers or one section).
struct Region {
    std::uint64_t offset = 0;
    std::uint64_t available = 0;
};

[[nodiscard]] std::optional<Region> region_for(const Image& image, std::uint32_t rva) noexcept {
    const std::uint64_t headers =
        std::min<std::uint64_t>(image.optional.size_of_headers, image.file_size);
    if (rva < headers) {
        return Region{.offset = rva, .available = headers - rva};
    }
    const Section* s = image.section_for_rva(rva);
    if (s == nullptr) {
        return std::nullopt;
    }
    const std::uint32_t delta = rva - s->virtual_address;
    if (delta >= s->file_backed_size()) {
        return std::nullopt; // zero-filled tail: not in the file
    }
    return Region{.offset = std::uint64_t{s->pointer_to_raw_data} + delta,
                  .available = std::uint64_t{s->file_backed_size()} - delta};
}

[[nodiscard]] Result<std::uint64_t> offset_of(const Image& image, std::uint64_t rva,
                                              std::uint64_t len, std::string_view what) {
    if (rva > u32_max || len > u32_max) {
        return fail(
            std::format("{}: RVA 0x{:x} (+0x{:x}) is outside the 32-bit image", what, rva, len));
    }
    const auto off =
        rva_to_offset(image, static_cast<std::uint32_t>(rva), static_cast<std::uint32_t>(len));
    if (!off) {
        return fail(
            std::format("{}: RVA range [0x{:x}, 0x{:x}) is not file-backed", what, rva, rva + len));
    }
    return *off;
}

[[nodiscard]] Result<std::string> read_cstring(const Image& image, const Bytes& bytes,
                                               std::uint32_t rva, std::string_view what) {
    const auto r = region_for(image, rva);
    if (!r) {
        return fail(std::format("{}: string RVA 0x{:x} is not file-backed", what, rva));
    }
    const std::uint64_t limit = std::min<std::uint64_t>(r->available, max_string);
    const auto span = bytes.view(r->offset, limit);
    const auto nul = std::ranges::find(span, std::byte{0});
    if (nul == span.end()) {
        return fail(std::format("{}: string at RVA 0x{:x} has no terminator within {} bytes", what,
                                rva, limit));
    }
    return escape(span.first(static_cast<std::size_t>(nul - span.begin())));
}

[[nodiscard]] std::string section_label(std::size_t index, const Section& s) {
    return std::format("section {} ({})", index + 1, s.name);
}

// ---------------------------------------------------------------------------------------
// Headers and section table (fatal on error)

[[nodiscard]] Result<Image> parse_headers(const Bytes& b) {
    Image img;
    img.file_size = b.size();
    if (!b.has(0, 64)) {
        return fail(std::format("file is {} bytes; a DOS header needs 64", b.size()));
    }
    if (b.le<std::uint16_t>(0) != dos_magic) {
        return fail("missing MZ signature at offset 0");
    }
    img.pe_offset = b.le<std::uint32_t>(0x3C);
    const std::uint64_t pe = img.pe_offset;
    if (!b.has(pe, 24)) {
        return fail(std::format("e_lfanew 0x{:x}: NT headers (24 bytes) exceed file size 0x{:x}",
                                pe, b.size()));
    }
    if (b.le<std::uint32_t>(pe) != nt_signature) {
        return fail(std::format("missing PE\\0\\0 signature at offset 0x{:x}", pe));
    }

    FileHeader& fh = img.file;
    fh.machine = b.le<std::uint16_t>(pe + 4);
    fh.number_of_sections = b.le<std::uint16_t>(pe + 6);
    fh.time_date_stamp = b.le<std::uint32_t>(pe + 8);
    fh.pointer_to_symbol_table = b.le<std::uint32_t>(pe + 12);
    fh.number_of_symbols = b.le<std::uint32_t>(pe + 16);
    fh.size_of_optional_header = b.le<std::uint16_t>(pe + 20);
    fh.characteristics = b.le<std::uint16_t>(pe + 22);
    if (fh.machine != machine_amd64) {
        return fail(std::format("unsupported machine 0x{:04x}; accepted: 0x{:04x} (AMD64)",
                                fh.machine, machine_amd64));
    }

    const std::uint64_t opt = pe + 24;
    if (fh.size_of_optional_header < optional_fixed_size) {
        return fail(std::format("SizeOfOptionalHeader is {}; PE32+ needs at least {}",
                                fh.size_of_optional_header, optional_fixed_size));
    }
    if (!b.has(opt, fh.size_of_optional_header)) {
        return fail(std::format("optional header [0x{:x}, 0x{:x}) exceeds file size 0x{:x}", opt,
                                opt + fh.size_of_optional_header, b.size()));
    }
    OptionalHeader& oh = img.optional;
    oh.magic = b.le<std::uint16_t>(opt);
    if (oh.magic != magic_pe32plus) {
        return fail(std::format("unsupported optional header magic 0x{:x}{}; accepted: 0x{:x} "
                                "(PE32+)",
                                oh.magic, oh.magic == 0x10B ? " (PE32)" : "", magic_pe32plus));
    }
    oh.major_linker_version = b.le<std::uint8_t>(opt + 2);
    oh.minor_linker_version = b.le<std::uint8_t>(opt + 3);
    oh.size_of_code = b.le<std::uint32_t>(opt + 4);
    oh.size_of_initialized_data = b.le<std::uint32_t>(opt + 8);
    oh.size_of_uninitialized_data = b.le<std::uint32_t>(opt + 12);
    oh.address_of_entry_point = b.le<std::uint32_t>(opt + 16);
    oh.base_of_code = b.le<std::uint32_t>(opt + 20);
    oh.image_base = b.le<std::uint64_t>(opt + 24);
    oh.section_alignment = b.le<std::uint32_t>(opt + 32);
    oh.file_alignment = b.le<std::uint32_t>(opt + 36);
    oh.major_os_version = b.le<std::uint16_t>(opt + 40);
    oh.minor_os_version = b.le<std::uint16_t>(opt + 42);
    oh.major_image_version = b.le<std::uint16_t>(opt + 44);
    oh.minor_image_version = b.le<std::uint16_t>(opt + 46);
    oh.major_subsystem_version = b.le<std::uint16_t>(opt + 48);
    oh.minor_subsystem_version = b.le<std::uint16_t>(opt + 50);
    oh.win32_version_value = b.le<std::uint32_t>(opt + 52);
    oh.size_of_image = b.le<std::uint32_t>(opt + 56);
    oh.size_of_headers = b.le<std::uint32_t>(opt + 60);
    oh.checksum = b.le<std::uint32_t>(opt + 64);
    oh.subsystem = b.le<std::uint16_t>(opt + 68);
    oh.dll_characteristics = b.le<std::uint16_t>(opt + 70);
    oh.size_of_stack_reserve = b.le<std::uint64_t>(opt + 72);
    oh.size_of_stack_commit = b.le<std::uint64_t>(opt + 80);
    oh.size_of_heap_reserve = b.le<std::uint64_t>(opt + 88);
    oh.size_of_heap_commit = b.le<std::uint64_t>(opt + 96);
    oh.loader_flags = b.le<std::uint32_t>(opt + 104);
    oh.number_of_rva_and_sizes = b.le<std::uint32_t>(opt + 108);

    const std::uint32_t dirs = std::min<std::uint32_t>(oh.number_of_rva_and_sizes, directory_count);
    if (oh.number_of_rva_and_sizes > directory_count) {
        img.diagnostics.push_back(
            {.where = "optional header",
             .message = std::format("NumberOfRvaAndSizes is {}; only the first {} are defined",
                                    oh.number_of_rva_and_sizes, directory_count)});
    }
    if (optional_fixed_size + (8ULL * dirs) > fh.size_of_optional_header) {
        return fail(std::format("NumberOfRvaAndSizes {} needs {} bytes of optional header; "
                                "SizeOfOptionalHeader is {}",
                                oh.number_of_rva_and_sizes, optional_fixed_size + (8ULL * dirs),
                                fh.size_of_optional_header));
    }
    for (std::uint32_t i = 0; i < dirs; ++i) {
        const std::uint64_t at = opt + optional_fixed_size + (8ULL * i);
        oh.directories.at(i) = {.rva = b.le<std::uint32_t>(at),
                                .size = b.le<std::uint32_t>(at + 4)};
    }

    if (!std::has_single_bit(oh.file_alignment)) {
        img.diagnostics.push_back(
            {.where = "optional header",
             .message =
                 std::format("FileAlignment 0x{:x} is not a power of two", oh.file_alignment)});
    }
    if (!std::has_single_bit(oh.section_alignment) || oh.section_alignment < oh.file_alignment) {
        img.diagnostics.push_back(
            {.where = "optional header",
             .message = std::format("SectionAlignment 0x{:x} is not a power of two >= "
                                    "FileAlignment 0x{:x}",
                                    oh.section_alignment, oh.file_alignment)});
    } else if (oh.size_of_image % oh.section_alignment != 0) {
        img.diagnostics.push_back(
            {.where = "optional header",
             .message = std::format("SizeOfImage 0x{:x} is not a multiple of SectionAlignment",
                                    oh.size_of_image)});
    }

    const std::uint64_t table = opt + fh.size_of_optional_header;
    const std::uint64_t table_size = std::uint64_t{fh.number_of_sections} * section_header_size;
    if (!b.has(table, table_size)) {
        return fail(std::format("section table [0x{:x}, 0x{:x}) for {} sections exceeds file "
                                "size 0x{:x}",
                                table, table + table_size, fh.number_of_sections, b.size()));
    }
    if (oh.size_of_headers > b.size()) {
        return fail(std::format("SizeOfHeaders 0x{:x} exceeds file size 0x{:x}", oh.size_of_headers,
                                b.size()));
    }
    if (fh.number_of_sections == 0 || fh.number_of_sections > 96) {
        img.diagnostics.push_back(
            {.where = "file header",
             .message = std::format("NumberOfSections is {} (the specification allows 1..96)",
                                    fh.number_of_sections)});
    }

    std::uint64_t previous_end = 0;
    for (std::size_t i = 0; i < fh.number_of_sections; ++i) {
        const std::uint64_t at = table + (i * section_header_size);
        Section s;
        for (std::size_t k = 0; k < s.raw_name.size(); ++k) {
            s.raw_name.at(k) = b.le<std::uint8_t>(at + k);
        }
        const auto raw = b.view(at, 8);
        const auto nul = std::ranges::find(raw, std::byte{0});
        s.name = escape(raw.first(static_cast<std::size_t>(nul - raw.begin())));
        s.virtual_size = b.le<std::uint32_t>(at + 8);
        s.virtual_address = b.le<std::uint32_t>(at + 12);
        s.size_of_raw_data = b.le<std::uint32_t>(at + 16);
        s.pointer_to_raw_data = b.le<std::uint32_t>(at + 20);
        s.characteristics = b.le<std::uint32_t>(at + 36);
        const std::string label = section_label(i, s);

        if (s.size_of_raw_data != 0 && !b.has(s.pointer_to_raw_data, s.size_of_raw_data)) {
            return fail(std::format("{}: raw data [0x{:x}, 0x{:x}) exceeds file size 0x{:x}", label,
                                    s.pointer_to_raw_data,
                                    std::uint64_t{s.pointer_to_raw_data} + s.size_of_raw_data,
                                    b.size()));
        }
        const std::uint64_t vend = std::uint64_t{s.virtual_address} + s.mapped_size();
        if (vend > oh.size_of_image) {
            return fail(std::format("{}: virtual range [0x{:x}, 0x{:x}) exceeds SizeOfImage "
                                    "0x{:x}",
                                    label, s.virtual_address, vend, oh.size_of_image));
        }
        if (s.virtual_address < oh.size_of_headers) {
            return fail(std::format("{}: starts at RVA 0x{:x}, inside the headers (SizeOfHeaders "
                                    "0x{:x})",
                                    label, s.virtual_address, oh.size_of_headers));
        }
        if (s.virtual_address < previous_end) {
            return fail(std::format("{}: starts at RVA 0x{:x}, before the end of the previous "
                                    "section (0x{:x})",
                                    label, s.virtual_address, previous_end));
        }
        if (std::has_single_bit(oh.section_alignment) &&
            s.virtual_address % oh.section_alignment != 0) {
            img.diagnostics.push_back(
                {.where = label,
                 .message = std::format("VirtualAddress 0x{:x} is not aligned to "
                                        "SectionAlignment 0x{:x}",
                                        s.virtual_address, oh.section_alignment)});
        }
        previous_end = vend;
        img.sections.push_back(std::move(s));
    }

    if (oh.address_of_entry_point != 0) {
        const Section* s = img.section_for_rva(oh.address_of_entry_point);
        if (s == nullptr || (s->characteristics & scn_mem_execute) == 0) {
            img.diagnostics.push_back(
                {.where = "optional header",
                 .message = std::format("AddressOfEntryPoint 0x{:x} is not inside an executable "
                                        "section",
                                        oh.address_of_entry_point)});
        }
    }
    return img;
}

// ---------------------------------------------------------------------------------------
// Tables (each one independently; errors are reported per table)

[[nodiscard]] Result<std::vector<ImportedSymbol>> parse_thunks(const Image& img, const Bytes& b,
                                                               std::uint32_t names_rva,
                                                               std::uint32_t address_rva,
                                                               std::string_view what) {
    std::vector<ImportedSymbol> out;
    for (std::uint64_t i = 0; i < max_thunks; ++i) {
        const std::uint64_t rva = names_rva + (8 * i);
        auto off = offset_of(img, rva, 8, std::format("{}: thunk {}", what, i));
        if (!off) {
            return std::unexpected(off.error());
        }
        const auto v = b.le<std::uint64_t>(*off);
        if (v == 0) {
            return out;
        }
        ImportedSymbol s;
        const std::uint64_t slot = address_rva + (8 * i);
        if (slot > u32_max) {
            return fail(std::format("{}: thunk {} address slot overflows the image", what, i));
        }
        s.thunk_rva = static_cast<std::uint32_t>(slot);
        if ((v >> 63) != 0) {
            if ((v & 0x7FFF'FFFF'FFFF'0000ULL) != 0) {
                return fail(
                    std::format("{}: ordinal thunk {} has reserved bits set (0x{:x})", what, i, v));
            }
            s.ordinal = static_cast<std::uint16_t>(v & 0xFFFF);
        } else {
            if ((v >> 31) != 0) {
                return fail(std::format("{}: hint/name thunk {} has reserved bits set (0x{:x})",
                                        what, i, v));
            }
            const auto hint_name = static_cast<std::uint32_t>(v);
            auto hoff = offset_of(img, hint_name, 2, std::format("{}: hint of thunk {}", what, i));
            if (!hoff) {
                return std::unexpected(hoff.error());
            }
            s.hint = b.le<std::uint16_t>(*hoff);
            auto name =
                read_cstring(img, b, hint_name + 2, std::format("{}: name of thunk {}", what, i));
            if (!name) {
                return std::unexpected(name.error());
            }
            s.name = std::move(*name);
        }
        out.push_back(std::move(s));
    }
    return fail(std::format("{}: more than {} thunks without a terminator", what, max_thunks));
}

[[nodiscard]] Result<std::vector<ImportedModule>> parse_imports(const Image& img, const Bytes& b) {
    const DataDirectory& dir = img.directory(Dir::imports);
    std::vector<ImportedModule> out;
    for (std::uint64_t k = 0; k < max_descriptors; ++k) {
        auto off = offset_of(img, dir.rva + (20 * k), 20, std::format("import descriptor {}", k));
        if (!off) {
            return std::unexpected(off.error());
        }
        ImportedModule m;
        m.lookup_table_rva = b.le<std::uint32_t>(*off);
        m.time_date_stamp = b.le<std::uint32_t>(*off + 4);
        m.forwarder_chain = b.le<std::uint32_t>(*off + 8);
        const auto name_rva = b.le<std::uint32_t>(*off + 12);
        m.address_table_rva = b.le<std::uint32_t>(*off + 16);
        if (m.lookup_table_rva == 0 && m.time_date_stamp == 0 && m.forwarder_chain == 0 &&
            name_rva == 0 && m.address_table_rva == 0) {
            return out;
        }
        const std::string what = std::format("import descriptor {}", k);
        auto name = read_cstring(img, b, name_rva, what);
        if (!name) {
            return std::unexpected(name.error());
        }
        m.dll = std::move(*name);
        if (m.address_table_rva == 0) {
            return fail(std::format("{} ({}): FirstThunk is 0", what, m.dll));
        }
        const std::uint32_t names_rva =
            m.lookup_table_rva != 0 ? m.lookup_table_rva : m.address_table_rva;
        auto syms = parse_thunks(img, b, names_rva, m.address_table_rva,
                                 std::format("{} ({})", what, m.dll));
        if (!syms) {
            return std::unexpected(syms.error());
        }
        m.symbols = std::move(*syms);
        out.push_back(std::move(m));
    }
    return fail(
        std::format("more than {} import descriptors without a terminator", max_descriptors));
}

[[nodiscard]] Result<std::vector<DelayImportedModule>>
parse_delay_imports(const Image& img, const Bytes& b, std::vector<Diagnostic>& diags) {
    const DataDirectory& dir = img.directory(Dir::delay_imports);
    std::vector<DelayImportedModule> out;
    for (std::uint64_t k = 0; k < max_descriptors; ++k) {
        const std::string what = std::format("delay import descriptor {}", k);
        auto off = offset_of(img, dir.rva + (32 * k), 32, what);
        if (!off) {
            return std::unexpected(off.error());
        }
        std::array<std::uint32_t, 8> f{};
        for (std::size_t i = 0; i < f.size(); ++i) {
            f.at(i) = b.le<std::uint32_t>(*off + (4 * i));
        }
        if (std::ranges::all_of(f, [](std::uint32_t v) { return v == 0; })) {
            return out;
        }
        DelayImportedModule m;
        m.attributes = f[0];
        std::uint32_t name_rva = f[1];
        m.module_handle_rva = f[2];
        m.address_table_rva = f[3];
        m.name_table_rva = f[4];
        m.bound_table_rva = f[5];
        m.unload_table_rva = f[6];
        m.time_date_stamp = f[7];
        if ((m.attributes & 1U) == 0) {
            // Pre-VC7 format: fields hold VAs. Convert each non-zero one to an RVA.
            diags.push_back({.where = what, .message = "Attributes bit 0 clear: fields are VAs"});
            for (std::uint32_t* p : {&name_rva, &m.module_handle_rva, &m.address_table_rva,
                                     &m.name_table_rva, &m.bound_table_rva, &m.unload_table_rva}) {
                if (*p == 0) {
                    continue;
                }
                const std::uint64_t va = *p;
                if (va < img.optional.image_base || va - img.optional.image_base > u32_max) {
                    return fail(std::format("{}: VA 0x{:x} is outside the image", what, va));
                }
                *p = static_cast<std::uint32_t>(va - img.optional.image_base);
            }
        }
        auto name = read_cstring(img, b, name_rva, what);
        if (!name) {
            return std::unexpected(name.error());
        }
        m.dll = std::move(*name);
        if (m.name_table_rva == 0 || m.address_table_rva == 0) {
            return fail(std::format("{} ({}): name table or address table RVA is 0", what, m.dll));
        }
        auto syms = parse_thunks(img, b, m.name_table_rva, m.address_table_rva,
                                 std::format("{} ({})", what, m.dll));
        if (!syms) {
            return std::unexpected(syms.error());
        }
        m.symbols = std::move(*syms);
        out.push_back(std::move(m));
    }
    return fail(
        std::format("more than {} delay import descriptors without a terminator", max_descriptors));
}

[[nodiscard]] Result<Exports> parse_exports(const Image& img, const Bytes& b) {
    const DataDirectory& dir = img.directory(Dir::exports);
    auto off = offset_of(img, dir.rva, 40, "export directory");
    if (!off) {
        return std::unexpected(off.error());
    }
    Exports e;
    e.time_date_stamp = b.le<std::uint32_t>(*off + 4);
    const auto name_rva = b.le<std::uint32_t>(*off + 12);
    e.ordinal_base = b.le<std::uint32_t>(*off + 16);
    e.address_table_entries = b.le<std::uint32_t>(*off + 20);
    e.name_pointers = b.le<std::uint32_t>(*off + 24);
    const auto functions_rva = b.le<std::uint32_t>(*off + 28);
    const auto names_rva = b.le<std::uint32_t>(*off + 32);
    const auto ordinals_rva = b.le<std::uint32_t>(*off + 36);

    if (name_rva != 0) {
        auto name = read_cstring(img, b, name_rva, "export directory name");
        if (!name) {
            return std::unexpected(name.error());
        }
        e.dll_name = std::move(*name);
    }
    if (e.address_table_entries > max_thunks || e.name_pointers > max_thunks) {
        return fail(std::format("export directory: {} functions / {} names exceed the limit {}",
                                e.address_table_entries, e.name_pointers, max_thunks));
    }
    if (std::uint64_t{e.ordinal_base} + e.address_table_entries > u32_max) {
        return fail("export directory: ordinal base + entries overflows");
    }
    auto foff =
        offset_of(img, functions_rva, 4ULL * e.address_table_entries, "export address table");
    if (!foff) {
        return std::unexpected(foff.error());
    }
    auto noff = offset_of(img, names_rva, 4ULL * e.name_pointers, "export name pointer table");
    if (!noff) {
        return std::unexpected(noff.error());
    }
    auto ooff = offset_of(img, ordinals_rva, 2ULL * e.name_pointers, "export ordinal table");
    if (!ooff) {
        return std::unexpected(ooff.error());
    }

    std::vector<std::vector<std::string>> names(e.address_table_entries);
    for (std::uint64_t j = 0; j < e.name_pointers; ++j) {
        const auto index = b.le<std::uint16_t>(*ooff + (2 * j));
        if (index >= e.address_table_entries) {
            return fail(std::format("export name {} maps to index {}, but the address table has "
                                    "{} entries",
                                    j, index, e.address_table_entries));
        }
        auto name = read_cstring(img, b, b.le<std::uint32_t>(*noff + (4 * j)),
                                 std::format("export name {}", j));
        if (!name) {
            return std::unexpected(name.error());
        }
        names.at(index).push_back(std::move(*name));
    }

    const std::uint64_t dir_end = std::uint64_t{dir.rva} + dir.size;
    for (std::uint32_t i = 0; i < e.address_table_entries; ++i) {
        const auto rva = b.le<std::uint32_t>(*foff + (4ULL * i));
        if (rva == 0) {
            continue; // unused ordinal
        }
        ExportedSymbol s;
        s.ordinal = e.ordinal_base + i;
        s.rva = rva;
        auto& n = names.at(i);
        if (!n.empty()) {
            s.name = n.front();
            s.aliases.assign(std::next(n.begin()), n.end());
        }
        if (rva >= dir.rva && rva < dir_end) {
            auto fwd =
                read_cstring(img, b, rva, std::format("export ordinal {} forwarder", s.ordinal));
            if (!fwd) {
                return std::unexpected(fwd.error());
            }
            s.forwarder = std::move(*fwd);
        }
        e.symbols.push_back(std::move(s));
    }
    return e;
}

[[nodiscard]] std::uint32_t relocation_width(std::uint8_t type) noexcept {
    switch (type) {
    case 0:
        return 0; // ABSOLUTE (padding)
    case 1:       // HIGH
    case 2:
        return 2; // LOW
    case 10:
        return 8; // DIR64
    default:
        return 4; // HIGHLOW, HIGHADJ and architecture-specific 32-bit forms
    }
}

[[nodiscard]] Result<Relocations> parse_relocations(const Image& img, const Bytes& b,
                                                    std::vector<Diagnostic>& diags) {
    const DataDirectory& dir = img.directory(Dir::base_relocations);
    auto off = offset_of(img, dir.rva, dir.size, "base relocation table");
    if (!off) {
        return std::unexpected(off.error());
    }
    Relocations r;
    std::uint64_t pos = 0;
    while (pos < dir.size) {
        if (dir.size - pos < 8) {
            return fail(std::format("base relocation table: {} trailing bytes after block {}",
                                    dir.size - pos, r.blocks));
        }
        const auto page = b.le<std::uint32_t>(*off + pos);
        const auto block = b.le<std::uint32_t>(*off + pos + 4);
        if (page == 0 && block == 0) {
            diags.push_back({.where = "base relocation table",
                             .message = std::format("zero block header at +0x{:x} ends the table "
                                                    "before its declared size 0x{:x}",
                                                    pos, dir.size)});
            break;
        }
        if (block < 8 || block > dir.size - pos || (block - 8) % 2 != 0) {
            return fail(std::format("base relocation block {} at +0x{:x}: SizeOfBlock {} is "
                                    "invalid ({} bytes remain)",
                                    r.blocks, pos, block, dir.size - pos));
        }
        for (std::uint64_t e = 8; e < block; e += 2) {
            const auto entry = b.le<std::uint16_t>(*off + pos + e);
            const auto type = static_cast<std::uint8_t>(entry >> 12);
            const std::uint64_t target = std::uint64_t{page} + (entry & 0xFFFU);
            if (type != 0 && target + relocation_width(type) > img.optional.size_of_image) {
                return fail(std::format("base relocation block {}: {} target RVA 0x{:x} exceeds "
                                        "SizeOfImage 0x{:x}",
                                        r.blocks, relocation_type_name(type), target,
                                        img.optional.size_of_image));
            }
            r.entries.push_back(
                {.rva = static_cast<std::uint32_t>(target & u32_max), .type = type});
            ++r.count_by_type.at(type);
        }
        pos += block;
        ++r.blocks;
    }
    return r;
}

[[nodiscard]] Result<std::uint32_t> va_to_rva(const Image& img, std::uint64_t va,
                                              std::string_view what) {
    if (va < img.optional.image_base || va - img.optional.image_base > u32_max) {
        return fail(std::format("{}: VA 0x{:x} is outside the image based at 0x{:x}", what, va,
                                img.optional.image_base));
    }
    return static_cast<std::uint32_t>(va - img.optional.image_base);
}

[[nodiscard]] Result<Tls> parse_tls(const Image& img, const Bytes& b) {
    const DataDirectory& dir = img.directory(Dir::tls);
    auto off = offset_of(img, dir.rva, 40, "TLS directory");
    if (!off) {
        return std::unexpected(off.error());
    }
    Tls t;
    t.start_of_raw_data = b.le<std::uint64_t>(*off);
    t.end_of_raw_data = b.le<std::uint64_t>(*off + 8);
    t.address_of_index = b.le<std::uint64_t>(*off + 16);
    t.address_of_callbacks = b.le<std::uint64_t>(*off + 24);
    t.size_of_zero_fill = b.le<std::uint32_t>(*off + 32);
    t.characteristics = b.le<std::uint32_t>(*off + 36);
    if (t.end_of_raw_data < t.start_of_raw_data) {
        return fail(std::format("TLS directory: EndAddressOfRawData 0x{:x} < "
                                "StartAddressOfRawData 0x{:x}",
                                t.end_of_raw_data, t.start_of_raw_data));
    }
    if (t.address_of_callbacks == 0) {
        return t;
    }
    auto rva = va_to_rva(img, t.address_of_callbacks, "TLS callback array");
    if (!rva) {
        return std::unexpected(rva.error());
    }
    for (std::uint64_t i = 0; i < max_tls_callbacks; ++i) {
        auto coff = offset_of(img, *rva + (8 * i), 8, std::format("TLS callback {}", i));
        if (!coff) {
            return std::unexpected(coff.error());
        }
        const auto cb = b.le<std::uint64_t>(*coff);
        if (cb == 0) {
            return t;
        }
        t.callbacks.push_back(cb);
    }
    return fail(std::format("TLS callback array: more than {} entries without a terminator",
                            max_tls_callbacks));
}

[[nodiscard]] Result<ExceptionTable> parse_exceptions(const Image& img, const Bytes& b,
                                                      std::vector<Diagnostic>& diags) {
    const DataDirectory& dir = img.directory(Dir::exceptions);
    if (dir.size % 12 != 0) {
        diags.push_back({.where = "exception table",
                         .message = std::format("size 0x{:x} is not a multiple of 12; trailing "
                                                "{} bytes ignored",
                                                dir.size, dir.size % 12)});
    }
    ExceptionTable t;
    t.entries = dir.size / 12;
    auto off = offset_of(img, dir.rva, 12ULL * t.entries, "exception table");
    if (!off) {
        return std::unexpected(off.error());
    }
    std::uint32_t previous = 0;
    for (std::uint64_t i = 0; i < t.entries; ++i) {
        const auto begin = b.le<std::uint32_t>(*off + (12 * i));
        const auto end = b.le<std::uint32_t>(*off + (12 * i) + 4);
        if (i > 0 && begin <= previous) {
            t.sorted = false;
        }
        previous = begin;
        const Section* s = img.section_for_rva(begin);
        const bool inside = s != nullptr && (s->characteristics & scn_mem_execute) != 0 &&
                            end <= std::uint64_t{s->virtual_address} + s->mapped_size();
        if (begin >= end || !inside) {
            ++t.invalid_ranges;
        }
    }
    return t;
}

template <class T, class F>
void run_table(Table<T>& table, const DataDirectory& dir, F&& parse_fn) {
    if (dir.rva == 0) {
        table.status = TableStatus::absent;
        return;
    }
    auto r = std::forward<F>(parse_fn)();
    if (r) {
        table.status = TableStatus::ok;
        table.value = std::move(*r);
    } else {
        table.status = TableStatus::invalid;
        table.error = r.error().message;
    }
}

} // namespace

const Section* Image::section_for_rva(std::uint32_t rva) const noexcept {
    for (const Section& s : sections) {
        if (rva >= s.virtual_address &&
            std::uint64_t{rva} < std::uint64_t{s.virtual_address} + s.mapped_size()) {
            return &s;
        }
    }
    return nullptr;
}

std::optional<std::uint64_t> rva_to_offset(const Image& image, std::uint32_t rva,
                                           std::uint32_t len) noexcept {
    const auto r = region_for(image, rva);
    if (!r || len > r->available) {
        return std::nullopt;
    }
    return r->offset;
}

Result<std::vector<std::byte>> read_image_window(const Image& image,
                                                 std::span<const std::byte> file, std::uint32_t rva,
                                                 std::uint32_t length) {
    const auto end = std::uint64_t{rva} + length;
    if (length > max_inspection_window || end > image.optional.size_of_image) {
        return fail("requested RVA window exceeds SizeOfImage or the 64 KiB inspection limit");
    }
    if (file.size() != image.file_size) {
        return fail("input length differs from the parsed PE file");
    }
    std::vector<std::byte> out(length, std::byte{0});
    auto copy_extent = [&](std::uint32_t start, std::uint32_t count, std::uint32_t offset) {
        const auto first = std::max(rva, start);
        const auto last = std::min(end, std::uint64_t{start} + count);
        if (first >= last) {
            return true;
        }
        const auto source = std::uint64_t{offset} + (first - start);
        const auto size = last - first;
        if (source + size > file.size()) {
            return false;
        }
        std::ranges::copy(file.subspan(source, size), out.begin() + (first - rva));
        return true;
    };
    if (!copy_extent(0, image.optional.size_of_headers, 0)) {
        return fail("header window extends beyond the file");
    }
    for (const auto& section : image.sections) {
        if (!copy_extent(section.virtual_address, section.file_backed_size(),
                         section.pointer_to_raw_data)) {
            return fail(std::format("section {} extends beyond the file", section.name));
        }
    }
    return out;
}

const char* relocation_type_name(std::uint8_t type) noexcept {
    switch (type) {
    case 0:
        return "ABSOLUTE";
    case 1:
        return "HIGH";
    case 2:
        return "LOW";
    case 3:
        return "HIGHLOW";
    case 4:
        return "HIGHADJ";
    case 10:
        return "DIR64";
    default:
        return "OTHER";
    }
}

Result<Image> parse(std::span<const std::byte> file) {
    const Bytes b(file);
    auto img = parse_headers(b);
    if (!img) {
        return img;
    }
    Image& i = *img;
    std::vector<Diagnostic> diags;

    for (const auto d : {Dir::imports, Dir::delay_imports, Dir::exports, Dir::base_relocations,
                         Dir::tls, Dir::exceptions}) {
        const DataDirectory& dir = i.directory(d);
        if (dir.rva == 0 && dir.size != 0) {
            diags.push_back({.where = "data directory",
                             .message = std::format("directory {} has RVA 0 but size 0x{:x}",
                                                    static_cast<int>(d), dir.size)});
        }
    }
    run_table(i.imports, i.directory(Dir::imports), [&] { return parse_imports(i, b); });
    run_table(i.delay_imports, i.directory(Dir::delay_imports),
              [&] { return parse_delay_imports(i, b, diags); });
    run_table(i.exports, i.directory(Dir::exports), [&] { return parse_exports(i, b); });
    run_table(i.relocations, i.directory(Dir::base_relocations),
              [&] { return parse_relocations(i, b, diags); });
    run_table(i.tls, i.directory(Dir::tls), [&] { return parse_tls(i, b); });
    run_table(i.exceptions, i.directory(Dir::exceptions),
              [&] { return parse_exceptions(i, b, diags); });

    i.diagnostics.insert(i.diagnostics.end(), std::make_move_iterator(diags.begin()),
                         std::make_move_iterator(diags.end()));
    return img;
}

} // namespace loader::pe
