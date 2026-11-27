#pragma once

// PE32+ (AMD64) image parser. Reads a file image held in memory; never maps or executes it.
//
// parse() validates the DOS/NT headers and the section table. Any failure there is fatal
// and returned as an error. Each data table (imports, delay imports, exports, base
// relocations, TLS, exception table) is then parsed on its own: a malformed table is
// marked invalid with a message and the rest of the inventory is still produced.
//
// Reference: Microsoft PE/COFF specification
// (https://learn.microsoft.com/en-us/windows/win32/debug/pe-format).

#include <harness/error.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace loader::pe {

inline constexpr std::uint16_t machine_amd64 = 0x8664;
inline constexpr std::uint16_t magic_pe32plus = 0x20B;
inline constexpr std::size_t directory_count = 16;

// Data directory indices (PE spec, "Optional Header Data Directories").
enum class Dir : std::uint8_t {
    exports = 0,
    imports = 1,
    resources = 2,
    exceptions = 3,
    certificates = 4,
    base_relocations = 5,
    debug = 6,
    architecture = 7,
    global_ptr = 8,
    tls = 9,
    load_config = 10,
    bound_imports = 11,
    iat = 12,
    delay_imports = 13,
    clr = 14,
    reserved = 15,
};

struct FileHeader {
    std::uint16_t machine = 0;
    std::uint16_t number_of_sections = 0;
    std::uint32_t time_date_stamp = 0;
    std::uint32_t pointer_to_symbol_table = 0;
    std::uint32_t number_of_symbols = 0;
    std::uint16_t size_of_optional_header = 0;
    std::uint16_t characteristics = 0;
};

struct DataDirectory {
    std::uint32_t rva = 0;
    std::uint32_t size = 0;
};

struct OptionalHeader {
    std::uint16_t magic = 0;
    std::uint8_t major_linker_version = 0;
    std::uint8_t minor_linker_version = 0;
    std::uint32_t size_of_code = 0;
    std::uint32_t size_of_initialized_data = 0;
    std::uint32_t size_of_uninitialized_data = 0;
    std::uint32_t address_of_entry_point = 0;
    std::uint32_t base_of_code = 0;
    std::uint64_t image_base = 0;
    std::uint32_t section_alignment = 0;
    std::uint32_t file_alignment = 0;
    std::uint16_t major_os_version = 0;
    std::uint16_t minor_os_version = 0;
    std::uint16_t major_image_version = 0;
    std::uint16_t minor_image_version = 0;
    std::uint16_t major_subsystem_version = 0;
    std::uint16_t minor_subsystem_version = 0;
    std::uint32_t win32_version_value = 0;
    std::uint32_t size_of_image = 0;
    std::uint32_t size_of_headers = 0;
    std::uint32_t checksum = 0;
    std::uint16_t subsystem = 0;
    std::uint16_t dll_characteristics = 0;
    std::uint64_t size_of_stack_reserve = 0;
    std::uint64_t size_of_stack_commit = 0;
    std::uint64_t size_of_heap_reserve = 0;
    std::uint64_t size_of_heap_commit = 0;
    std::uint32_t loader_flags = 0;
    std::uint32_t number_of_rva_and_sizes = 0;
    // Always directory_count entries; entries beyond number_of_rva_and_sizes stay zero.
    std::array<DataDirectory, directory_count> directories{};
};

struct Section {
    std::array<std::uint8_t, 8> raw_name{};
    std::string name; // raw_name up to the first NUL, non-printable bytes escaped as \xNN
    std::uint32_t virtual_size = 0;
    std::uint32_t virtual_address = 0;
    std::uint32_t size_of_raw_data = 0;
    std::uint32_t pointer_to_raw_data = 0;
    std::uint32_t characteristics = 0;

    // Bytes the loader maps for this section: VirtualSize, or SizeOfRawData when
    // VirtualSize is 0 (allowed by the spec for some linkers).
    [[nodiscard]] std::uint32_t mapped_size() const noexcept {
        return virtual_size != 0 ? virtual_size : size_of_raw_data;
    }
    // Bytes of the mapped extent that come from the file.
    [[nodiscard]] std::uint32_t file_backed_size() const noexcept {
        return size_of_raw_data < mapped_size() ? size_of_raw_data : mapped_size();
    }
    // Part of the mapped extent that is not backed by file data and must be zero-filled.
    [[nodiscard]] std::uint32_t zero_tail() const noexcept {
        return mapped_size() - file_backed_size();
    }
};

struct ImportedSymbol {
    std::optional<std::uint16_t> ordinal; // set for import by ordinal
    std::uint16_t hint = 0;               // import by name only
    std::string name;                     // empty for import by ordinal
    std::uint32_t thunk_rva = 0;          // IAT slot the loader writes
};

struct ImportedModule {
    std::string dll;
    std::uint32_t lookup_table_rva = 0; // OriginalFirstThunk (0: names read from the IAT)
    std::uint32_t address_table_rva = 0;
    std::uint32_t time_date_stamp = 0;
    std::uint32_t forwarder_chain = 0;
    std::vector<ImportedSymbol> symbols;
};

struct DelayImportedModule {
    std::string dll;
    std::uint32_t attributes = 0; // bit 0: fields are RVAs (always set by current linkers)
    std::uint32_t module_handle_rva = 0;
    std::uint32_t address_table_rva = 0;
    std::uint32_t name_table_rva = 0;
    std::uint32_t bound_table_rva = 0;
    std::uint32_t unload_table_rva = 0;
    std::uint32_t time_date_stamp = 0;
    std::vector<ImportedSymbol> symbols;
};

struct ExportedSymbol {
    std::uint32_t ordinal = 0;        // biased (OrdinalBase + index)
    std::optional<std::string> name;  // first name in name-pointer-table order
    std::vector<std::string> aliases; // further names bound to the same ordinal
    std::uint32_t rva = 0;
    std::optional<std::string> forwarder; // "dll.symbol" when the RVA points into the directory
};

struct Exports {
    std::string dll_name;
    std::uint32_t time_date_stamp = 0;
    std::uint32_t ordinal_base = 0;
    std::uint32_t address_table_entries = 0;
    std::uint32_t name_pointers = 0;
    std::vector<ExportedSymbol> symbols; // ordered by ordinal; empty slots omitted
};

struct Relocation {
    std::uint32_t rva = 0;
    std::uint8_t type = 0; // IMAGE_REL_BASED_* (0 ABSOLUTE padding, 10 DIR64, ...)
};

struct Relocations {
    std::uint32_t blocks = 0;
    std::vector<Relocation> entries; // in file order, padding entries included
    std::array<std::uint64_t, 16> count_by_type{};
};

struct Tls {
    std::uint64_t start_of_raw_data = 0; // VAs, as stored in the image
    std::uint64_t end_of_raw_data = 0;
    std::uint64_t address_of_index = 0;
    std::uint64_t address_of_callbacks = 0;
    std::uint32_t size_of_zero_fill = 0;
    std::uint32_t characteristics = 0;
    std::vector<std::uint64_t> callbacks; // VAs, terminator excluded
};

struct ExceptionTable {
    std::uint32_t entries = 0;
    bool sorted = true;               // strictly ascending BeginAddress
    std::uint32_t invalid_ranges = 0; // Begin >= End, or outside every executable section
};

enum class TableStatus : std::uint8_t { absent, ok, invalid };

template <class T>
struct Table {
    TableStatus status = TableStatus::absent;
    T value{};
    std::string error; // set when status == invalid
};

// Non-fatal findings about the headers (unusual but loadable values).
struct Diagnostic {
    std::string where;
    std::string message;
};

struct Image {
    std::uint64_t file_size = 0;
    std::uint32_t pe_offset = 0; // e_lfanew
    FileHeader file;
    OptionalHeader optional;
    std::vector<Section> sections;
    Table<std::vector<ImportedModule>> imports;
    Table<std::vector<DelayImportedModule>> delay_imports;
    Table<Exports> exports;
    Table<Relocations> relocations;
    Table<Tls> tls;
    Table<ExceptionTable> exceptions;
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] const DataDirectory& directory(Dir d) const noexcept {
        return optional.directories.at(static_cast<std::size_t>(d));
    }
    // Section whose mapped extent contains `rva`, or nullptr.
    [[nodiscard]] const Section* section_for_rva(std::uint32_t rva) const noexcept;
};

[[nodiscard]] harness::Result<Image> parse(std::span<const std::byte> file);

// Inspect a window of the logical image at its preferred base. Raw section padding is
// excluded; virtual tails and alignment gaps read as zero. Supply the file used by parse().
inline constexpr std::uint32_t max_inspection_window = 64 * 1024;
[[nodiscard]] harness::Result<std::vector<std::byte>>
read_image_window(const Image& image, std::span<const std::byte> file, std::uint32_t rva,
                  std::uint32_t length);

// File offset of `len` bytes starting at `rva`, if they are all inside the headers or the
// file-backed part of a single section.
[[nodiscard]] std::optional<std::uint64_t> rva_to_offset(const Image& image, std::uint32_t rva,
                                                         std::uint32_t len) noexcept;

[[nodiscard]] const char* relocation_type_name(std::uint8_t type) noexcept;

} // namespace loader::pe
