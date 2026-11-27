#include "inventory.hpp"

#include <harness/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <loader/pe.hpp>
#include <string_view>
#include <vector>

namespace inspector {

namespace {

namespace json = harness::json;
namespace pe = loader::pe;

constexpr std::array<std::string_view, pe::directory_count> directory_names{
    "exports", "imports",       "resources",  "exceptions", "certificates", "base_relocations",
    "debug",   "architecture",  "global_ptr", "tls",        "load_config",  "bound_imports",
    "iat",     "delay_imports", "clr",        "reserved"};

// Directories that may be present but whose contents this version does not parse.
constexpr std::array<pe::Dir, 8> unparsed{
    pe::Dir::resources,  pe::Dir::certificates, pe::Dir::debug,         pe::Dir::architecture,
    pe::Dir::global_ptr, pe::Dir::load_config,  pe::Dir::bound_imports, pe::Dir::clr};

std::string_view status_name(pe::TableStatus s) noexcept {
    switch (s) {
    case pe::TableStatus::absent:
        return "absent";
    case pe::TableStatus::ok:
        return "ok";
    case pe::TableStatus::invalid:
        return "invalid";
    }
    return "invalid";
}

template <class T>
json::Value table_head(const pe::Table<T>& t) {
    auto v = json::Value::object().set("status", status_name(t.status));
    if (t.status == pe::TableStatus::invalid) {
        v.set("error", t.error);
    }
    return v;
}

json::Value input_json(const Input& in) {
    return json::Value::object().set("path", in.path).set("size", in.size).set("sha256", in.sha256);
}

json::Value headers_json(const pe::Image& img) {
    const auto& f = img.file;
    const auto& o = img.optional;
    auto dirs = json::Value::array();
    for (std::size_t i = 0; i < pe::directory_count; ++i) {
        const auto& d = o.directories.at(i);
        dirs.push(json::Value::object()
                      .set("index", i)
                      .set("name", directory_names.at(i))
                      .set("rva", d.rva)
                      .set("size", d.size));
    }
    return json::Value::object()
        .set("pe_offset", img.pe_offset)
        .set("file", json::Value::object()
                         .set("machine", f.machine)
                         .set("number_of_sections", f.number_of_sections)
                         .set("time_date_stamp", f.time_date_stamp)
                         .set("pointer_to_symbol_table", f.pointer_to_symbol_table)
                         .set("number_of_symbols", f.number_of_symbols)
                         .set("size_of_optional_header", f.size_of_optional_header)
                         .set("characteristics", f.characteristics))
        .set("optional", json::Value::object()
                             .set("magic", o.magic)
                             .set("major_linker_version", o.major_linker_version)
                             .set("minor_linker_version", o.minor_linker_version)
                             .set("size_of_code", o.size_of_code)
                             .set("size_of_initialized_data", o.size_of_initialized_data)
                             .set("size_of_uninitialized_data", o.size_of_uninitialized_data)
                             .set("address_of_entry_point", o.address_of_entry_point)
                             .set("base_of_code", o.base_of_code)
                             .set("image_base", o.image_base)
                             .set("section_alignment", o.section_alignment)
                             .set("file_alignment", o.file_alignment)
                             .set("major_os_version", o.major_os_version)
                             .set("minor_os_version", o.minor_os_version)
                             .set("major_image_version", o.major_image_version)
                             .set("minor_image_version", o.minor_image_version)
                             .set("major_subsystem_version", o.major_subsystem_version)
                             .set("minor_subsystem_version", o.minor_subsystem_version)
                             .set("win32_version_value", o.win32_version_value)
                             .set("size_of_image", o.size_of_image)
                             .set("size_of_headers", o.size_of_headers)
                             .set("checksum", o.checksum)
                             .set("subsystem", o.subsystem)
                             .set("dll_characteristics", o.dll_characteristics)
                             .set("size_of_stack_reserve", o.size_of_stack_reserve)
                             .set("size_of_stack_commit", o.size_of_stack_commit)
                             .set("size_of_heap_reserve", o.size_of_heap_reserve)
                             .set("size_of_heap_commit", o.size_of_heap_commit)
                             .set("loader_flags", o.loader_flags)
                             .set("number_of_rva_and_sizes", o.number_of_rva_and_sizes)
                             .set("data_directories", std::move(dirs)));
}

json::Value sections_json(const pe::Image& img) {
    auto out = json::Value::array();
    std::size_t index = 1;
    for (const auto& s : img.sections) {
        auto raw = json::Value::array();
        for (const auto byte : s.raw_name) {
            raw.push(byte);
        }
        out.push(json::Value::object()
                     .set("number", index++)
                     .set("name", s.name)
                     .set("raw_name", std::move(raw))
                     .set("virtual_address", s.virtual_address)
                     .set("virtual_size", s.virtual_size)
                     .set("size_of_raw_data", s.size_of_raw_data)
                     .set("pointer_to_raw_data", s.pointer_to_raw_data)
                     .set("characteristics", s.characteristics)
                     .set("zero_tail", s.zero_tail()));
    }
    return out;
}

json::Value symbols_json(const std::vector<pe::ImportedSymbol>& syms) {
    auto out = json::Value::array();
    for (const auto& s : syms) {
        auto v = json::Value::object();
        if (s.ordinal) {
            v.set("ordinal", *s.ordinal);
        } else {
            v.set("name", s.name).set("hint", s.hint);
        }
        out.push(std::move(v.set("thunk_rva", s.thunk_rva)));
    }
    return out;
}

json::Value imports_json(const pe::Table<std::vector<pe::ImportedModule>>& t) {
    auto v = table_head(t);
    if (t.status != pe::TableStatus::ok) {
        return v;
    }
    auto modules = json::Value::array();
    std::size_t symbols = 0;
    for (const auto& m : t.value) {
        symbols += m.symbols.size();
        modules.push(json::Value::object()
                         .set("dll", m.dll)
                         .set("lookup_table_rva", m.lookup_table_rva)
                         .set("address_table_rva", m.address_table_rva)
                         .set("time_date_stamp", m.time_date_stamp)
                         .set("forwarder_chain", m.forwarder_chain)
                         .set("symbols", symbols_json(m.symbols)));
    }
    return v.set("module_count", t.value.size())
        .set("symbol_count", symbols)
        .set("modules", std::move(modules));
}

json::Value delay_imports_json(const pe::Table<std::vector<pe::DelayImportedModule>>& t) {
    auto v = table_head(t);
    if (t.status != pe::TableStatus::ok) {
        return v;
    }
    auto modules = json::Value::array();
    std::size_t symbols = 0;
    for (const auto& m : t.value) {
        symbols += m.symbols.size();
        modules.push(json::Value::object()
                         .set("dll", m.dll)
                         .set("attributes", m.attributes)
                         .set("module_handle_rva", m.module_handle_rva)
                         .set("address_table_rva", m.address_table_rva)
                         .set("name_table_rva", m.name_table_rva)
                         .set("bound_table_rva", m.bound_table_rva)
                         .set("unload_table_rva", m.unload_table_rva)
                         .set("time_date_stamp", m.time_date_stamp)
                         .set("symbols", symbols_json(m.symbols)));
    }
    return v.set("module_count", t.value.size())
        .set("symbol_count", symbols)
        .set("modules", std::move(modules));
}

json::Value exports_json(const pe::Table<pe::Exports>& t) {
    auto v = table_head(t);
    if (t.status != pe::TableStatus::ok) {
        return v;
    }
    const auto& e = t.value;
    auto syms = json::Value::array();
    for (const auto& s : e.symbols) {
        auto sv = json::Value::object().set("ordinal", s.ordinal);
        sv.set("name", s.name ? json::Value(*s.name) : json::Value(nullptr));
        if (!s.aliases.empty()) {
            auto a = json::Value::array();
            for (const auto& n : s.aliases) {
                a.push(n);
            }
            sv.set("aliases", std::move(a));
        }
        sv.set("rva", s.rva);
        if (s.forwarder) {
            sv.set("forwarder", *s.forwarder);
        }
        syms.push(std::move(sv));
    }
    return v.set("dll_name", e.dll_name)
        .set("time_date_stamp", e.time_date_stamp)
        .set("ordinal_base", e.ordinal_base)
        .set("address_table_entries", e.address_table_entries)
        .set("name_pointers", e.name_pointers)
        .set("symbols", std::move(syms));
}

json::Value relocations_json(const pe::Table<pe::Relocations>& t, const Options& opt) {
    auto v = table_head(t);
    if (t.status != pe::TableStatus::ok) {
        return v;
    }
    const auto& r = t.value;
    auto by_type = json::Value::object();
    for (std::size_t type = 0; type < r.count_by_type.size(); ++type) {
        if (r.count_by_type.at(type) != 0) {
            by_type.set(std::to_string(type), r.count_by_type.at(type));
        }
    }
    v.set("blocks", r.blocks).set("entries_total", r.entries.size()).set("by_type", by_type);
    if (opt.relocation_entries) {
        auto list = json::Value::array();
        for (const auto& e : r.entries) {
            list.push(json::Value::array().push(e.rva).push(e.type));
        }
        v.set("entries", std::move(list));
    }
    return v;
}

json::Value tls_json(const pe::Table<pe::Tls>& t) {
    auto v = table_head(t);
    if (t.status != pe::TableStatus::ok) {
        return v;
    }
    const auto& x = t.value;
    auto cbs = json::Value::array();
    for (const auto cb : x.callbacks) {
        cbs.push(cb);
    }
    return v.set("start_of_raw_data", x.start_of_raw_data)
        .set("end_of_raw_data", x.end_of_raw_data)
        .set("address_of_index", x.address_of_index)
        .set("address_of_callbacks", x.address_of_callbacks)
        .set("size_of_zero_fill", x.size_of_zero_fill)
        .set("characteristics", x.characteristics)
        .set("callbacks", std::move(cbs));
}

json::Value exceptions_json(const pe::Table<pe::ExceptionTable>& t) {
    auto v = table_head(t);
    if (t.status != pe::TableStatus::ok) {
        return v;
    }
    return v.set("entries", t.value.entries)
        .set("sorted", t.value.sorted)
        .set("invalid_ranges", t.value.invalid_ranges);
}

} // namespace

bool tables_ok(const pe::Image& image) noexcept {
    const auto bad = [](pe::TableStatus s) {
        return s == pe::TableStatus::invalid;
    };
    return !bad(image.imports.status) && !bad(image.delay_imports.status) &&
           !bad(image.exports.status) && !bad(image.relocations.status) && !bad(image.tls.status) &&
           !bad(image.exceptions.status);
}

json::Value inventory(const Input& input, const pe::Image& image, const Options& options) {
    auto diags = json::Value::array();
    for (const auto& d : image.diagnostics) {
        diags.push(json::Value::object().set("where", d.where).set("message", d.message));
    }
    auto not_parsed = json::Value::array();
    for (const auto d : unparsed) {
        if (image.directory(d).rva != 0) {
            not_parsed.push(directory_names.at(static_cast<std::size_t>(d)));
        }
    }
    return json::Value::object()
        .set("schema", schema)
        .set("tool", "executable-inspector")
        .set("input", input_json(input))
        .set("status", tables_ok(image) ? "ok" : "table_errors")
        .set("headers", headers_json(image))
        .set("sections", sections_json(image))
        .set("imports", imports_json(image.imports))
        .set("delay_imports", delay_imports_json(image.delay_imports))
        .set("exports", exports_json(image.exports))
        .set("relocations", relocations_json(image.relocations, options))
        .set("tls", tls_json(image.tls))
        .set("exceptions", exceptions_json(image.exceptions))
        .set("present_not_parsed", std::move(not_parsed))
        .set("diagnostics", std::move(diags));
}

json::Value failure(const Input& input, std::string_view error) {
    return json::Value::object()
        .set("schema", schema)
        .set("tool", "executable-inspector")
        .set("input", input_json(input))
        .set("status", "header_error")
        .set("error", error);
}

} // namespace inspector
